// =============================================================================
// AUTO-GENERATED FROM runtime/**/module.yaml — DO NOT EDIT BY HAND (M9.1)
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace ark::runtime {

enum class ModuleKind : uint8_t {
    Kernel = 0,
    Extension = 1,
};

enum class BootPhase : uint8_t {
    PreLaunch = 0,
    DeferredGlReady = 1,
    PostReadyDiagnostics = 2,
};

struct CapabilityBindingSpec {
    std::string_view capability;
    std::span<const std::string_view> required_binding_keys{};
};

struct ModuleManifest {
    std::string_view id;
    ModuleKind kind = ModuleKind::Kernel;
    std::string_view group;
    bool required_in_safe_mode = false;
    std::span<const std::string_view> depends_on;
    std::span<const std::string_view> public_depends;
    std::span<const std::string_view> private_depends;
    std::span<const std::string_view> order_depends;
    std::span<const std::string_view> required_binding_keys;
    std::span<const std::string_view> declared_capabilities;
    std::span<const std::string_view> provides_ports;
    std::span<const std::string_view> requires_ports;
    std::span<const std::string_view> optional_ports{};
    std::span<const std::string_view> core_facets{};
    uint8_t boot_phase = 0;
    std::span<const CapabilityBindingSpec> capability_binding_keys{};
};

namespace manifests {
namespace detail {

inline constexpr std::array<std::string_view, 1> kCAbiBridgeProvidesPorts = {"IRuntimeServicesRegistryPort"};
inline constexpr std::array<std::string_view, 2> kCAbiBridgeCoreFacets = {"mod_bus", "code_patch"};
inline constexpr std::array<std::string_view, 8> kIsolationRequiredBindings = {"symbol:ScorePolicy::cloud_clears", "symbol:ScorePolicy::cloud_scores", "symbol:ScorePolicy::normal_offline", "symbol:ScorePolicy::normal_submit", "symbol:ScorePolicy::online_eligible", "symbol:ScorePolicy::rebuild_score_objects", "symbol:ScorePolicy::reload_score_rows", "symbol:cocos2d::network::HttpClient::send"};
inline constexpr std::array<std::string_view, 3> kIsolationDeclaredCapabilities = {"cloud_sync_filter", "custom_sqlite_purge", "not_saved_builders"};
inline constexpr std::array<std::string_view, 1> kIsolationProvidesPorts = {"ISandboxIsolationPort"};
inline constexpr std::array<std::string_view, 1> kIsolationCoreFacets = {"hook"};
inline constexpr std::array<std::string_view, 1> kAnomalyDeps = {"isolation"};
inline constexpr std::array<std::string_view, 1> kAnomalyPublicDeps = {"isolation"};
inline constexpr std::array<std::string_view, 1> kAnomalyRequiresPorts = {"ISandboxIsolationPort"};
inline constexpr std::array<std::string_view, 2> kAnomalyCoreFacets = {"hook", "rtti"};
inline constexpr std::array<std::string_view, 2> kRegistryProvidesPorts = {"IHookArbitrationPort", "IRegistryPort"};
inline constexpr std::array<std::string_view, 1> kRegistryOptionalPorts = {"IRuntimeServicesRegistryPort"};
inline constexpr std::array<std::string_view, 2> kRegistryCoreFacets = {"mod_bus", "network_mode"};
inline constexpr std::array<std::string_view, 1> kNotePipelineDeps = {"registry"};
inline constexpr std::array<std::string_view, 1> kNotePipelinePrivateDeps = {"registry"};
inline constexpr std::array<std::string_view, 7> kNotePipelineRequiredBindings = {"symbol:ChartCompile::logic_factory", "symbol:ChartCompile::render_factory", "symbol:InputPipeline::touch_start", "symbol:NotePipeline::parse_note_dispatch", "symbol:ScoreState::registerJudge", "symbol:ScoreState::registerMiss", "symbol:TrackLayer::prepare_render"};
inline constexpr std::array<std::string_view, 1> kNotePipelineDeclaredCapabilities = {"note_render_transforms"};
inline constexpr std::array<std::string_view, 1> kNotePipelineProvidesPorts = {"INotePipelinePort"};
inline constexpr std::array<std::string_view, 2> kNotePipelineCoreFacets = {"hook", "rtti"};
inline constexpr std::array<std::string_view, 2> kStorageRequiredBindings = {"symbol:SettingsLayerTabContent::create", "symbol:SettingsLayerV2TextToggle::create"};
inline constexpr std::array<std::string_view, 3> kStorageProvidesPorts = {"IHistoryPort", "IModStoragePort", "ISettingsPort"};
inline constexpr std::array<std::string_view, 1> kStorageOptionalPorts = {"IRuntimeServicesRegistryPort"};
inline constexpr std::array<std::string_view, 1> kStorageCoreFacets = {"hook"};
inline constexpr std::array<std::string_view, 3> kNetDeps = {"isolation", "registry", "storage"};
inline constexpr std::array<std::string_view, 3> kNetPrivateDeps = {"isolation", "registry", "storage"};
inline constexpr std::array<std::string_view, 2> kNetRequiredBindings = {"symbol:cocos2d::network::HttpClient::processResponse", "symbol:cocos2d::network::HttpClient::send"};
inline constexpr std::array<std::string_view, 5> kNetDeclaredCapabilities = {"net_c_abi", "net_native_observe", "net_native_route", "net_observe", "net_route"};
inline constexpr std::array<std::string_view, 2> kNetRequiresPorts = {"IRegistryPort", "ISandboxIsolationPort"};
inline constexpr std::array<std::string_view, 3> kNetCoreFacets = {"hook", "mod_bus", "network_mode"};
inline constexpr std::array<std::string_view, 1> kUiBridgeDeps = {"registry"};
inline constexpr std::array<std::string_view, 1> kUiBridgeOrderDeps = {"registry"};
inline constexpr std::array<std::string_view, 4> kUiBridgeRequiredBindings = {"symbol:Gfx::shader_set_float", "symbol:cocos2d::Director::getInstance", "symbol:cocos2d::Ref::release", "symbol:cocos2d::Ref::retain"};
inline constexpr std::array<std::string_view, 4> kUiBridgeDeclaredCapabilities = {"csb_patcher", "node_ids", "ui_layout", "ui_tree"};
inline constexpr std::array<std::string_view, 3> kUiBridgeProvidesPorts = {"ITweenPort", "IUiBridgePort", "IUiTreePort"};
inline constexpr std::array<std::string_view, 4> kUiBridgeCoreFacets = {"hook", "rtti", "vfs", "mod_bus"};
inline constexpr std::array<std::string_view, 1> kDirectorTickDeps = {"ui_bridge"};
inline constexpr std::array<std::string_view, 1> kDirectorTickOrderDeps = {"ui_bridge"};
inline constexpr std::array<std::string_view, 1> kDirectorTickRequiredBindings = {"rtti:N7cocos2d19DisplayLinkDirectorE"};
inline constexpr std::array<std::string_view, 2> kDirectorTickCoreFacets = {"hook", "rtti"};
inline constexpr std::array<std::string_view, 1> kIpcDeps = {"director_tick"};
inline constexpr std::array<std::string_view, 1> kIpcOrderDeps = {"director_tick"};
inline constexpr std::array<std::string_view, 1> kPlatformBridgeDeps = {"director_tick"};
inline constexpr std::array<std::string_view, 1> kPlatformBridgeOrderDeps = {"director_tick"};
inline constexpr std::array<std::string_view, 3> kPlatformBridgeDeclaredCapabilities = {"platform_bridge", "platform_jni_bridge", "revisioned_asset_store"};
inline constexpr std::array<std::string_view, 1> kPlatformBridgeProvidesPorts = {"IPlatformInputPort"};
inline constexpr std::array<std::string_view, 1> kPlatformBridgeCoreFacets = {"mod_bus"};
inline constexpr std::array<std::string_view, 1> kSceneLifecycleDeps = {"ui_bridge"};
inline constexpr std::array<std::string_view, 1> kSceneLifecyclePublicDeps = {"ui_bridge"};
inline constexpr std::array<std::string_view, 29> kSceneLifecycleRequiredBindings = {"rtti:ChapterSelectScene", "rtti:CourseGameResultScene", "rtti:CourseSelectScene", "rtti:FinaleSongIntroLayer", "rtti:GameScene", "rtti:HiddenSongIntroLayer", "rtti:MainMenuScene", "rtti:MapScene", "rtti:MapSelectScene", "rtti:NormalGameResultScene", "rtti:PartnerSelectDialog", "rtti:PauseLayer", "rtti:SettingsLayerV2", "rtti:SongSelectScene", "rtti:StartScene", "rtti:StorySceneV2", "rtti:TopBar", "rtti:VNScene", "rtti:WorldGameResultScene", "symbol:Gfx::texture_cache_get", "symbol:StartScene::StartScene", "symbol:cocos2d::Director::getInstance", "symbol:cocos2d::Director::pushScene", "symbol:cocos2d::Director::replaceScene", "symbol:cocos2d::Ref::autorelease", "symbol:cocos2d::Ref::release", "symbol:cocos2d::Scene::Scene", "symbol:cocos2d::TextureCache::removeUnusedTextures", "symbol:operator new@plt"};
inline constexpr std::array<std::string_view, 1> kSceneLifecycleDeclaredCapabilities = {"custom_scenes"};
inline constexpr std::array<std::string_view, 2> kSceneLifecycleProvidesPorts = {"ISceneDelegateRegistryPort", "ISceneLifecyclePort"};
inline constexpr std::array<std::string_view, 2> kSceneLifecycleRequiresPorts = {"ITweenPort", "IUiBridgePort"};
inline constexpr std::array<std::string_view, 1> kSceneLifecycleOptionalPorts = {"IRuntimeServicesRegistryPort"};
inline constexpr std::array<std::string_view, 2> kSceneLifecycleCoreFacets = {"hook", "rtti"};
inline constexpr std::array<std::string_view, 2> kTelemetryDeps = {"director_tick", "ui_bridge"};
inline constexpr std::array<std::string_view, 1> kTelemetryPrivateDeps = {"ui_bridge"};
inline constexpr std::array<std::string_view, 1> kTelemetryOrderDeps = {"director_tick"};
inline constexpr std::array<std::string_view, 3> kTelemetryRequiredBindings = {"rtti:GameScene", "symbol:GameModelDelegate::onNoteJudged thunk", "symbol:GameModelDelegate::onNoteMissed thunk"};
inline constexpr std::array<std::string_view, 1> kTelemetryDeclaredCapabilities = {"telemetry"};
inline constexpr std::array<std::string_view, 1> kTelemetryProvidesPorts = {"ITelemetryPort"};
inline constexpr std::array<std::string_view, 2> kTelemetryCoreFacets = {"hook", "rtti"};
inline constexpr std::array<std::string_view, 1> kTouchCapNativeTouchCancellationBindings = {"vtable_slot:GLViewImplSlots.HandleTouchesCancel"};
inline constexpr std::array<CapabilityBindingSpec, 1> kTouchCapabilityBindings = {CapabilityBindingSpec{"native_touch_cancellation", std::span<const std::string_view>{detail::kTouchCapNativeTouchCancellationBindings}}};
inline constexpr std::array<std::string_view, 2> kTouchDeps = {"platform_bridge", "ui_bridge"};
inline constexpr std::array<std::string_view, 2> kTouchPublicDeps = {"platform_bridge", "ui_bridge"};
inline constexpr std::array<std::string_view, 1> kTouchRequiredBindings = {"rtti:N7cocos2d10GLViewImplE"};
inline constexpr std::array<std::string_view, 1> kTouchDeclaredCapabilities = {"native_touch_cancellation"};
inline constexpr std::array<std::string_view, 1> kTouchProvidesPorts = {"ITouchRouterPort"};
inline constexpr std::array<std::string_view, 1> kTouchRequiresPorts = {"IUiBridgePort"};
inline constexpr std::array<std::string_view, 1> kTouchOptionalPorts = {"IPlatformInputPort"};
inline constexpr std::array<std::string_view, 2> kTouchCoreFacets = {"hook", "rtti"};
inline constexpr std::array<std::string_view, 2> kVfsDeps = {"isolation", "storage"};
inline constexpr std::array<std::string_view, 1> kVfsPrivateDeps = {"isolation"};
inline constexpr std::array<std::string_view, 1> kVfsOrderDeps = {"storage"};
inline constexpr std::array<std::string_view, 1> kVfsDeclaredCapabilities = {"vfs"};
inline constexpr std::array<std::string_view, 2> kVfsProvidesPorts = {"IVfsCachePort", "IVfsPort"};
inline constexpr std::array<std::string_view, 1> kVfsOptionalPorts = {"IRuntimeServicesRegistryPort"};
inline constexpr std::array<std::string_view, 3> kVfsCoreFacets = {"hook", "rtti", "vfs"};
inline constexpr std::array<std::string_view, 4> kAudioCapScheduledChartSfxBindings = {"struct_offset:FmodProviderBgmAbi.ScheduledVoiceVector", "struct_offset:FmodProviderBgmAbi.ScheduledVoiceRecordSize", "struct_offset:FmodProviderBgmAbi.ScheduledVoiceSound", "struct_offset:FmodProviderBgmAbi.ScheduledVoiceChannel"};
inline constexpr std::array<CapabilityBindingSpec, 1> kAudioCapabilityBindings = {CapabilityBindingSpec{"scheduled_chart_sfx", std::span<const std::string_view>{detail::kAudioCapScheduledChartSfxBindings}}};
inline constexpr std::array<std::string_view, 3> kAudioDeps = {"isolation", "ui_bridge", "vfs"};
inline constexpr std::array<std::string_view, 2> kAudioPrivateDeps = {"isolation", "ui_bridge"};
inline constexpr std::array<std::string_view, 1> kAudioOrderDeps = {"vfs"};
inline constexpr std::array<std::string_view, 3> kAudioDeclaredCapabilities = {"audio_control", "sfx_path_resolver", "scheduled_chart_sfx"};
inline constexpr std::array<std::string_view, 1> kAudioProvidesPorts = {"IAudioPort"};
inline constexpr std::array<std::string_view, 2> kAudioOptionalPorts = {"IRuntimeServicesRegistryPort", "ISandboxIsolationPort"};
inline constexpr std::array<std::string_view, 2> kAudioCoreFacets = {"hook", "vfs"};
inline constexpr std::array<std::string_view, 4> kCatalogDeps = {"isolation", "note_pipeline", "storage", "vfs"};
inline constexpr std::array<std::string_view, 2> kCatalogPublicDeps = {"note_pipeline", "storage"};
inline constexpr std::array<std::string_view, 2> kCatalogPrivateDeps = {"isolation", "vfs"};
inline constexpr std::array<std::string_view, 3> kCatalogProvidesPorts = {"ICatalogPort", "ICustomChartPort", "IParserExtensionPort"};
inline constexpr std::array<std::string_view, 1> kCatalogRequiresPorts = {"IModStoragePort"};
inline constexpr std::array<std::string_view, 3> kCatalogOptionalPorts = {"IRuntimeServicesRegistryPort", "ISandboxIsolationPort", "IVfsPort"};
inline constexpr std::array<std::string_view, 1> kCatalogCoreFacets = {"vfs"};
inline constexpr std::array<std::string_view, 4> kChartPipelineDeps = {"catalog", "isolation", "note_pipeline", "registry"};
inline constexpr std::array<std::string_view, 2> kChartPipelinePublicDeps = {"catalog", "isolation"};
inline constexpr std::array<std::string_view, 2> kChartPipelinePrivateDeps = {"note_pipeline", "registry"};
inline constexpr std::array<std::string_view, 27> kChartPipelineRequiredBindings = {"symbol:ChartCompile::aff_parse", "symbol:ChartCompile::arc_material", "symbol:ChartCompile::arc_mesh_init", "symbol:ChartCompile::arctap_position", "symbol:ChartCompile::ast_destroy", "symbol:ChartCompile::authored_arctap_gate", "symbol:ChartCompile::camera_control_gate", "symbol:ChartCompile::chart_destroy", "symbol:ChartCompile::get_or_create_arc_group", "symbol:ChartCompile::logic_factory", "symbol:ChartCompile::note_pos_resolve", "symbol:ChartCompile::parse_ast", "symbol:ChartCompile::parse_group", "symbol:ChartCompile::parse_note", "symbol:ChartCompile::parse_statement", "symbol:ChartCompile::render_arctap_ctor", "symbol:ChartCompile::render_factory", "symbol:ChartCompile::scenecontrol_gate", "symbol:ChartCompile::string_split", "symbol:ChartCompile::timing_event_ctor", "symbol:ChartCompile::timing_event_init", "symbol:ChartCompile::timing_vec_push", "symbol:ChartCompile::token_expect", "symbol:ChartCompile::token_read_float", "symbol:ChartCompile::token_read_ident", "symbol:ChartCompile::token_read_int", "symbol:cocos2d::Ref::autorelease"};
inline constexpr std::array<std::string_view, 1> kChartPipelineDeclaredCapabilities = {"chart_pipeline"};
inline constexpr std::array<std::string_view, 1> kChartPipelineProvidesPorts = {"IChartPipelinePort"};
inline constexpr std::array<std::string_view, 2> kChartPipelineRequiresPorts = {"INotePipelinePort", "ISandboxIsolationPort"};
inline constexpr std::array<std::string_view, 1> kChartPipelineOptionalPorts = {"IParserExtensionPort"};
inline constexpr std::array<std::string_view, 2> kChartPipelineCoreFacets = {"hook", "mod_bus"};
inline constexpr std::array<std::string_view, 5> kLifecycleHooksDeps = {"audio", "catalog", "isolation", "platform_bridge", "vfs"};
inline constexpr std::array<std::string_view, 5> kLifecycleHooksOrderDeps = {"audio", "catalog", "isolation", "platform_bridge", "vfs"};
inline constexpr std::array<std::string_view, 1> kLifecycleHooksRequiredBindings = {"rtti:AppDelegate"};
inline constexpr std::array<std::string_view, 2> kLifecycleHooksCoreFacets = {"hook", "rtti"};
inline constexpr std::array<std::string_view, 2> kLiveCatalogCapCustomPackClickFallbackBindings = {"symbol:SongDatabase::packSongs", "symbol:SongSelectScene::onPackClick"};
inline constexpr std::array<std::string_view, 1> kLiveCatalogCapCustomPackCoverRoutingBindings = {"symbol:Pack::imagePath"};
inline constexpr std::array<CapabilityBindingSpec, 2> kLiveCatalogCapabilityBindings = {CapabilityBindingSpec{"custom_pack_click_fallback", std::span<const std::string_view>{detail::kLiveCatalogCapCustomPackClickFallbackBindings}}, CapabilityBindingSpec{"custom_pack_cover_routing", std::span<const std::string_view>{detail::kLiveCatalogCapCustomPackCoverRoutingBindings}}};
inline constexpr std::array<std::string_view, 5> kLiveCatalogDeps = {"catalog", "isolation", "scene_lifecycle", "ui_bridge", "vfs"};
inline constexpr std::array<std::string_view, 4> kLiveCatalogPrivateDeps = {"catalog", "isolation", "scene_lifecycle", "ui_bridge"};
inline constexpr std::array<std::string_view, 1> kLiveCatalogOrderDeps = {"vfs"};
inline constexpr std::array<std::string_view, 25> kLiveCatalogRequiredBindings = {"symbol:Song::getAffPath", "symbol:Song::getAudioPath", "symbol:Song::getDifficulty", "symbol:Song::getJacketPath", "symbol:Song::isUnlocked", "symbol:SongDatabase::SongDatabase", "symbol:SongDatabase::addFavorite", "symbol:SongDatabase::packsById::insert", "symbol:SongDatabase::parsePacklist", "symbol:SongDatabase::parseSonglist", "symbol:SongDatabase::removeFavorite", "symbol:SongDatabase::songsById::destroy", "symbol:SongDatabase::songsById::insert", "symbol:SongDatabase::songsByIdx::destroy", "symbol:SongDifficulty::isUnlocked", "symbol:SongListLayer::updateSongList", "symbol:SongListLayer::~SongListLayer", "symbol:SongSelectionCell::onFavoriteClick", "symbol:SongSelectionCell::setSong", "symbol:SongUnlockCondition::SongUnlockCondition", "symbol:UserData::isPackOwned", "symbol:UserData::isPackOwnedByPtr", "symbol:UserData::isSongOwned", "symbol:operator new@plt", "symbol:std::__tree_balance_after_insert"};
inline constexpr std::array<std::string_view, 4> kLiveCatalogDeclaredCapabilities = {"live_catalog", "live_catalog_hooks", "custom_pack_cover_routing", "custom_pack_click_fallback"};
inline constexpr std::array<std::string_view, 2> kLiveCatalogRequiresPorts = {"ICatalogPort", "ICustomChartPort"};
inline constexpr std::array<std::string_view, 3> kLiveCatalogOptionalPorts = {"IParserExtensionPort", "ISandboxIsolationPort", "ISceneLifecyclePort"};
inline constexpr std::array<std::string_view, 4> kLiveCatalogCoreFacets = {"hook", "rtti", "vfs", "mod_bus"};
inline constexpr std::array<std::string_view, 4> kTimingDeps = {"audio", "chart_pipeline", "isolation", "note_pipeline"};
inline constexpr std::array<std::string_view, 4> kTimingPrivateDeps = {"audio", "chart_pipeline", "isolation", "note_pipeline"};
inline constexpr std::array<std::string_view, 4> kTimingRequiredBindings = {"symbol:GameModel::seek", "symbol:GameScene::relaunch", "symbol:GameTimeline::updateClock", "symbol:LogicChart::create"};
inline constexpr std::array<std::string_view, 2> kTimingDeclaredCapabilities = {"gameplay_timeline", "scroll_speed_hold"};
inline constexpr std::array<std::string_view, 1> kTimingProvidesPorts = {"IGameplayTimingPort"};
inline constexpr std::array<std::string_view, 2> kTimingRequiresPorts = {"IAudioPort", "ISandboxIsolationPort"};
inline constexpr std::array<std::string_view, 2> kTimingOptionalPorts = {"IChartPipelinePort", "INotePipelinePort"};
inline constexpr std::array<std::string_view, 1> kTimingCoreFacets = {"hook"};
inline constexpr std::array<std::string_view, 13> kGameplayCapCustomNoteJudgementBindings = {"symbol:ScoreState::registerJudge", "symbol:ScoreState::registerMiss", "struct_offset:GameplaySeams.TrackLayerCameraOffset", "struct_offset:GameplaySeams.GameCameraControllerOffset", "struct_offset:CocosCameraOffsets.CameraControllerCameraPtr", "struct_offset:CocosCameraOffsets.ProjectionMat4", "struct_offset:CocosCameraOffsets.ViewMat4", "struct_offset:CocosCameraOffsets.ViewProjectionMat4", "struct_offset:CocosCameraOffsets.ViewProjectionDirty", "symbol:cocos2d::Director::getInstance", "struct_offset:DirectorOffsets.OpenGLView", "struct_offset:GLViewOffsets.DesignWidth", "struct_offset:GLViewOffsets.DesignHeight"};
inline constexpr std::array<std::string_view, 4> kGameplayCapGameplayArcMeshRewindBindings = {"symbol:RenderArcNote::clipMesh", "symbol:ArcMeshSegment::setStart", "struct_offset:GameplaySeams.ArcSegmentStartPositionOffset", "struct_offset:ChartCompilationSignatures.RenderArcMeshChildOffset"};
inline constexpr std::array<std::string_view, 2> kGameplayCapGameplayBurstSuppressionBindings = {"symbol:NoteBurstRenderer::emitJudgement", "symbol:NoteBurstRenderer::emitSustain"};
inline constexpr std::array<std::string_view, 12> kGameplayCapGameplayCameraBindings = {"struct_offset:GameplaySeams.TrackLayerCameraOffset", "struct_offset:GameplaySeams.GameCameraControllerOffset", "struct_offset:CocosCameraOffsets.CameraControllerCameraPtr", "struct_offset:CocosCameraOffsets.ProjectionMat4", "struct_offset:CocosCameraOffsets.ViewMat4", "struct_offset:CocosCameraOffsets.ViewProjectionMat4", "struct_offset:CocosCameraOffsets.ViewProjectionDirty", "struct_offset:CocosCameraOffsets.CameraFlag", "symbol:cocos2d::Director::getInstance", "struct_offset:DirectorOffsets.OpenGLView", "struct_offset:GLViewOffsets.DesignWidth", "struct_offset:GLViewOffsets.DesignHeight"};
inline constexpr std::array<std::string_view, 1> kGameplayCapGameplayHitSfxSuppressionBindings = {"symbol:AudioManager::playEffect"};
inline constexpr std::array<std::string_view, 1> kGameplayCapGameplayNoFailBindings = {"struct_offset:GameplaySeams.GameSceneNoFailOffset"};
inline constexpr std::array<std::string_view, 30> kGameplayCapGameplayPreviewBindings = {"rtti:BackgroundImage", "rtti:GameSceneVisualControlHandler", "rtti:LogicCameraControl", "rtti:LogicSceneControl", "rtti:ScoreState", "rtti:TrackBase", "rtti:UILayer", "symbol:AffTokenizer::parse", "symbol:CameraController::reset", "symbol:GameLoadingScene::create", "symbol:GameModel::create", "symbol:GameModel::setPaused", "symbol:GameScene::GameScene", "symbol:GameScene::swapModel", "symbol:GameSceneVisualControlHandler::applyCameraControl", "symbol:GameSceneVisualControlHandler::applySceneControl", "symbol:LogicChart::create", "symbol:LogicChart::getFloorPosition", "symbol:LogicChart::setTimingGroupHidden", "symbol:Song::getBpmBase", "symbol:Song::getChartFlag", "symbol:Song::getDifficulty", "symbol:TrackLayer::init", "symbol:cocos2d::Director::getInstance", "symbol:cocos2d::Director::replaceScene", "symbol:cocos2d::Layer::Layer", "symbol:cocos2d::Ref::autorelease", "symbol:cocos2d::Ref::release", "symbol:cocos2d::Ref::retain", "symbol:operator new@plt"};
inline constexpr std::array<std::string_view, 2> kGameplayCapGameplayScoreSuppressionBindings = {"symbol:ScoreState::registerJudge", "symbol:ScoreState::registerMiss"};
inline constexpr std::array<std::string_view, 26> kGameplayCapTrackLanesBindings = {"struct_offset:GameplaySeams.TrackLayerCameraOffset", "struct_offset:GameplaySeams.GameCameraControllerOffset", "struct_offset:CocosCameraOffsets.CameraControllerCameraPtr", "struct_offset:CocosCameraOffsets.ProjectionMat4", "struct_offset:CocosCameraOffsets.ViewMat4", "struct_offset:CocosCameraOffsets.ViewProjectionMat4", "struct_offset:CocosCameraOffsets.ViewProjectionDirty", "struct_offset:CocosCameraOffsets.CameraFlag", "symbol:cocos2d::Director::getInstance", "struct_offset:DirectorOffsets.OpenGLView", "struct_offset:GLViewOffsets.DesignWidth", "struct_offset:GLViewOffsets.DesignHeight", "symbol:DrawNode::create", "symbol:Mat4::invert", "symbol:cocos2d::Ref::retain", "symbol:cocos2d::Ref::release", "vtable_slot:CocosNodeSlots.AddChildZOrder", "vtable_slot:CocosNodeSlots.RemoveFromParent", "vtable_slot:CocosNodeSlots.SetVisible", "vtable_slot:CocosNodeSlots.GetNodeToWorldTransform", "vtable_slot:CocosNodeSlots.SetNodeToParentTransform", "vtable_slot:CocosNodeSlots.SetCameraMask", "struct_offset:CocosDrawNodeOffsets.BufferCapacity", "struct_offset:CocosDrawNodeOffsets.BufferCount", "struct_offset:CocosDrawNodeOffsets.BufferPtr", "struct_offset:CocosDrawNodeOffsets.Dirty"};
inline constexpr std::array<std::string_view, 21> kGameplayCapTrackMesh3dBindings = {"struct_offset:GameplaySeams.TrackLayerCameraOffset", "struct_offset:GameplaySeams.GameCameraControllerOffset", "struct_offset:CocosCameraOffsets.CameraControllerCameraPtr", "struct_offset:CocosCameraOffsets.ProjectionMat4", "struct_offset:CocosCameraOffsets.ViewMat4", "struct_offset:CocosCameraOffsets.ViewProjectionMat4", "struct_offset:CocosCameraOffsets.ViewProjectionDirty", "symbol:cocos2d::Director::getInstance", "struct_offset:DirectorOffsets.OpenGLView", "struct_offset:GLViewOffsets.DesignWidth", "struct_offset:GLViewOffsets.DesignHeight", "symbol:DrawNode::create", "symbol:cocos2d::Ref::retain", "symbol:cocos2d::Ref::release", "vtable_slot:CocosNodeSlots.AddChildZOrder", "vtable_slot:CocosNodeSlots.RemoveFromParent", "vtable_slot:CocosNodeSlots.SetVisible", "struct_offset:CocosDrawNodeOffsets.BufferCapacity", "struct_offset:CocosDrawNodeOffsets.BufferCount", "struct_offset:CocosDrawNodeOffsets.BufferPtr", "struct_offset:CocosDrawNodeOffsets.Dirty"};
inline constexpr std::array<std::string_view, 26> kGameplayCapTrackTouchesBindings = {"struct_offset:GameplaySeams.TrackLayerCameraOffset", "struct_offset:GameplaySeams.GameCameraControllerOffset", "struct_offset:CocosCameraOffsets.CameraControllerCameraPtr", "struct_offset:CocosCameraOffsets.ProjectionMat4", "struct_offset:CocosCameraOffsets.ViewMat4", "struct_offset:CocosCameraOffsets.ViewProjectionMat4", "struct_offset:CocosCameraOffsets.ViewProjectionDirty", "struct_offset:CocosCameraOffsets.CameraFlag", "symbol:cocos2d::Director::getInstance", "struct_offset:DirectorOffsets.OpenGLView", "struct_offset:GLViewOffsets.DesignWidth", "struct_offset:GLViewOffsets.DesignHeight", "symbol:DrawNode::create", "symbol:Mat4::invert", "symbol:cocos2d::Ref::retain", "symbol:cocos2d::Ref::release", "vtable_slot:CocosNodeSlots.AddChildZOrder", "vtable_slot:CocosNodeSlots.RemoveFromParent", "vtable_slot:CocosNodeSlots.SetVisible", "vtable_slot:CocosNodeSlots.GetNodeToWorldTransform", "vtable_slot:CocosNodeSlots.SetNodeToParentTransform", "vtable_slot:CocosNodeSlots.SetCameraMask", "struct_offset:CocosDrawNodeOffsets.BufferCapacity", "struct_offset:CocosDrawNodeOffsets.BufferCount", "struct_offset:CocosDrawNodeOffsets.BufferPtr", "struct_offset:CocosDrawNodeOffsets.Dirty"};
inline constexpr std::array<CapabilityBindingSpec, 11> kGameplayCapabilityBindings = {CapabilityBindingSpec{"custom_note_judgement", std::span<const std::string_view>{detail::kGameplayCapCustomNoteJudgementBindings}}, CapabilityBindingSpec{"gameplay_arc_mesh_rewind", std::span<const std::string_view>{detail::kGameplayCapGameplayArcMeshRewindBindings}}, CapabilityBindingSpec{"gameplay_burst_suppression", std::span<const std::string_view>{detail::kGameplayCapGameplayBurstSuppressionBindings}}, CapabilityBindingSpec{"gameplay_camera", std::span<const std::string_view>{detail::kGameplayCapGameplayCameraBindings}}, CapabilityBindingSpec{"gameplay_hit_sfx_suppression", std::span<const std::string_view>{detail::kGameplayCapGameplayHitSfxSuppressionBindings}}, CapabilityBindingSpec{"gameplay_no_fail", std::span<const std::string_view>{detail::kGameplayCapGameplayNoFailBindings}}, CapabilityBindingSpec{"gameplay_preview", std::span<const std::string_view>{detail::kGameplayCapGameplayPreviewBindings}}, CapabilityBindingSpec{"gameplay_score_suppression", std::span<const std::string_view>{detail::kGameplayCapGameplayScoreSuppressionBindings}}, CapabilityBindingSpec{"track_lanes", std::span<const std::string_view>{detail::kGameplayCapTrackLanesBindings}}, CapabilityBindingSpec{"track_mesh_3d", std::span<const std::string_view>{detail::kGameplayCapTrackMesh3dBindings}}, CapabilityBindingSpec{"track_touches", std::span<const std::string_view>{detail::kGameplayCapTrackTouchesBindings}}};
inline constexpr std::array<std::string_view, 12> kGameplayDeps = {"audio", "catalog", "chart_pipeline", "isolation", "note_pipeline", "registry", "scene_lifecycle", "telemetry", "timing", "touch", "ui_bridge", "vfs"};
inline constexpr std::array<std::string_view, 4> kGameplayPublicDeps = {"catalog", "note_pipeline", "telemetry", "ui_bridge"};
inline constexpr std::array<std::string_view, 8> kGameplayPrivateDeps = {"audio", "isolation", "vfs", "chart_pipeline", "registry", "scene_lifecycle", "timing", "touch"};
inline constexpr std::array<std::string_view, 3> kGameplayRequiredBindings = {"rtti:GameScene", "struct_offset:GameplaySeams.GameSceneGameModelOffset", "struct_offset:GameplaySeams.GameSceneTrackLayerOffset"};
inline constexpr std::array<std::string_view, 11> kGameplayDeclaredCapabilities = {"custom_note_judgement", "gameplay_no_fail", "gameplay_score_suppression", "gameplay_burst_suppression", "gameplay_hit_sfx_suppression", "gameplay_arc_mesh_rewind", "gameplay_camera", "gameplay_preview", "track_lanes", "track_mesh_3d", "track_touches"};
inline constexpr std::array<std::string_view, 3> kGameplayProvidesPorts = {"IGameplayPort", "ILiveChartPort", "IGameplaySandboxPort"};
inline constexpr std::array<std::string_view, 3> kGameplayRequiresPorts = {"ISandboxIsolationPort", "ISceneDelegateRegistryPort", "IUiBridgePort"};
inline constexpr std::array<std::string_view, 8> kGameplayOptionalPorts = {"IAudioPort", "IChartPipelinePort", "IGameplayLaunchSourcePort", "IGameplayTimingPort", "INotePipelinePort", "ITelemetryPort", "ITouchRouterPort", "IVfsPort"};
inline constexpr std::array<std::string_view, 3> kGameplayCoreFacets = {"hook", "rtti", "mod_bus"};
inline constexpr std::array<std::string_view, 5> kGfxDeps = {"anomaly", "audio", "gameplay", "ui_bridge", "vfs"};
inline constexpr std::array<std::string_view, 5> kGfxPrivateDeps = {"anomaly", "audio", "gameplay", "ui_bridge", "vfs"};
inline constexpr std::array<std::string_view, 21> kGfxRequiredBindings = {"symbol:Gfx::gameplay_effect_root", "symbol:Gfx::node_shader_state", "symbol:Gfx::screen_fx_host_create", "symbol:Gfx::shader_cache_find", "symbol:Gfx::shader_cache_instance", "symbol:Gfx::shader_create", "symbol:Gfx::shader_refresh", "symbol:Gfx::shader_set_float", "symbol:Gfx::shader_set_texture", "symbol:Gfx::shader_set_vec2", "symbol:Gfx::shader_set_vec4", "symbol:Gfx::texture_cache_get", "symbol:Gfx::texture_cache_load", "symbol:Gfx::track_display_hide", "symbol:Gfx::track_display_show", "symbol:Gfx::track_info_mask", "symbol:Gfx::ui_group_opacity", "symbol:Gfx::video_factory", "symbol:cocos2d::Director::getInstance", "symbol:cocos2d::Ref::release", "symbol:cocos2d::Ref::retain"};
inline constexpr std::array<std::string_view, 2> kGfxDeclaredCapabilities = {"graphics_media", "specialscene_runtime"};
inline constexpr std::array<std::string_view, 1> kGfxProvidesPorts = {"ISpecialSceneTimelinePort"};
inline constexpr std::array<std::string_view, 4> kGfxOptionalPorts = {"IAudioPort", "IGameplayPort", "IUiBridgePort", "IVfsPort"};
inline constexpr std::array<std::string_view, 2> kGfxCoreFacets = {"rtti", "mod_bus"};
inline constexpr std::array<std::string_view, 5> kInputPipelineDeps = {"chart_pipeline", "gameplay", "isolation", "registry", "touch"};
inline constexpr std::array<std::string_view, 2> kInputPipelinePublicDeps = {"gameplay", "touch"};
inline constexpr std::array<std::string_view, 3> kInputPipelinePrivateDeps = {"chart_pipeline", "isolation", "registry"};
inline constexpr std::array<std::string_view, 8> kInputPipelineRequiredBindings = {"symbol:AdvancedInput::arctap_judge_call_site", "symbol:InputPipeline::arctap_hit_check", "symbol:InputPipeline::continuous_update", "symbol:InputPipeline::tap_settle", "symbol:InputPipeline::touch_move_active", "symbol:InputPipeline::touch_start", "symbol:ScoreState::registerJudge", "symbol:ScoreState::registerMiss"};
inline constexpr std::array<std::string_view, 1> kInputPipelineDeclaredCapabilities = {"input_pipeline"};
inline constexpr std::array<std::string_view, 1> kInputPipelineRequiresPorts = {"ISandboxIsolationPort"};
inline constexpr std::array<std::string_view, 3> kInputPipelineOptionalPorts = {"IChartPipelinePort", "IGameplayPort", "ITouchRouterPort"};
inline constexpr std::array<std::string_view, 2> kInputPipelineCoreFacets = {"hook", "mod_bus"};
inline constexpr std::array<std::string_view, 7> kSongSelectDeps = {"catalog", "gameplay", "registry", "scene_lifecycle", "storage", "telemetry", "ui_bridge"};
inline constexpr std::array<std::string_view, 2> kSongSelectPublicDeps = {"catalog", "storage"};
inline constexpr std::array<std::string_view, 5> kSongSelectPrivateDeps = {"gameplay", "registry", "scene_lifecycle", "telemetry", "ui_bridge"};
inline constexpr std::array<std::string_view, 5> kSongSelectRequiredBindings = {"rtti:PackListLayer", "rtti:SelectedSongLayer", "rtti:SongListLayer", "rtti:SongSelectScene", "symbol:SongDatabase::getSongById"};
inline constexpr std::array<std::string_view, 1> kSongSelectDeclaredCapabilities = {"song_select"};
inline constexpr std::array<std::string_view, 2> kSongSelectProvidesPorts = {"IGameplayLaunchSourcePort", "ISongSelectPort"};
inline constexpr std::array<std::string_view, 4> kSongSelectRequiresPorts = {"ICatalogPort", "IHistoryPort", "IHookArbitrationPort", "IUiBridgePort"};
inline constexpr std::array<std::string_view, 2> kSongSelectOptionalPorts = {"IGameplayPort", "IParserExtensionPort"};
inline constexpr std::array<std::string_view, 2> kSongSelectCoreFacets = {"hook", "rtti"};
inline constexpr std::array<std::string_view, 6> kI18nThemeDeps = {"audio", "gameplay", "scene_lifecycle", "song_select", "ui_bridge", "vfs"};
inline constexpr std::array<std::string_view, 1> kI18nThemePublicDeps = {"ui_bridge"};
inline constexpr std::array<std::string_view, 5> kI18nThemePrivateDeps = {"audio", "gameplay", "scene_lifecycle", "song_select", "vfs"};
inline constexpr std::array<std::string_view, 2> kI18nThemeRequiredBindings = {"rtti:N10cocostudio22BinLocalizationManagerE", "rtti:N9moFileLib21moFileReaderSingletonE"};
inline constexpr std::array<std::string_view, 2> kI18nThemeDeclaredCapabilities = {"i18n", "theme"};
inline constexpr std::array<std::string_view, 5> kI18nThemeOptionalPorts = {"IAudioPort", "ISceneLifecyclePort", "ISongSelectPort", "IUiTreePort", "IVfsPort"};
inline constexpr std::array<std::string_view, 4> kI18nThemeCoreFacets = {"hook", "rtti", "vfs", "mod_bus"};
inline constexpr std::array<std::string_view, 2> kWebviewDeps = {"director_tick", "platform_bridge"};
inline constexpr std::array<std::string_view, 2> kWebviewOrderDeps = {"director_tick", "platform_bridge"};
inline constexpr std::array<std::string_view, 2> kWebviewDeclaredCapabilities = {"webview_service", "webview_platform_backend"};
inline constexpr std::array<std::string_view, 1> kWebviewProvidesPorts = {"IWebViewPort"};
inline constexpr std::array<std::string_view, 2> kWebviewCoreFacets = {"mod_bus", "vfs"};
inline constexpr std::array<std::string_view, 5> kNativeMenuDeps = {"gameplay", "storage", "touch", "ui_bridge", "webview"};
inline constexpr std::array<std::string_view, 3> kNativeMenuPublicDeps = {"storage", "touch", "ui_bridge"};
inline constexpr std::array<std::string_view, 2> kNativeMenuPrivateDeps = {"gameplay", "webview"};
inline constexpr std::array<std::string_view, 14> kNativeMenuRequiredBindings = {"symbol:PauseLayer::createOverlay", "symbol:SettingsLayerTabContent::create", "symbol:SettingsLayerV2::addTabTitle", "symbol:SettingsLayerV2::appendPage", "symbol:SettingsLayerV2::create", "symbol:SettingsLayerV2TextToggle::create", "symbol:cocos2d::Ref::release", "symbol:cocos2d::Vector<SettingsWidget>::pushBack", "symbol:cocos2d::ui::Button::create", "symbol:cocos2d::ui::Button::setTitleFontName", "symbol:cocos2d::ui::Button::setTitleFontSize", "symbol:cocos2d::ui::Button::setTitleText", "symbol:cocos2d::ui::Widget::addTouchEventListener", "symbol:cocos2d::ui::Widget::updateSizeAndPosition"};
inline constexpr std::array<std::string_view, 2> kNativeMenuDeclaredCapabilities = {"native_settings_pages", "pause_overlay_hooks"};
inline constexpr std::array<std::string_view, 2> kNativeMenuRequiresPorts = {"ISettingsPort", "IUiBridgePort"};
inline constexpr std::array<std::string_view, 4> kNativeMenuOptionalPorts = {"IGameplayPort", "ITouchRouterPort", "IRuntimeServicesRegistryPort", "IWebViewPort"};
inline constexpr std::array<std::string_view, 2> kNativeMenuCoreFacets = {"hook", "vfs"};

} // namespace detail

inline constexpr ModuleManifest kCAbiBridge = {
    /* id */ "c_abi_bridge",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ true,
    /* depends_on */ std::span<const std::string_view>{},
    /* public_depends */ std::span<const std::string_view>{},
    /* private_depends */ std::span<const std::string_view>{},
    /* order_depends */ std::span<const std::string_view>{},
    /* required_binding_keys */ std::span<const std::string_view>{},
    /* declared_capabilities */ std::span<const std::string_view>{},
    /* provides_ports */ std::span<const std::string_view>{detail::kCAbiBridgeProvidesPorts},
    /* requires_ports */ std::span<const std::string_view>{},
    /* optional_ports */ std::span<const std::string_view>{},
    /* core_facets */ std::span<const std::string_view>{detail::kCAbiBridgeCoreFacets},
    /* boot_phase */ 0u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{},
};

inline constexpr ModuleManifest kIsolation = {
    /* id */ "isolation",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ false,
    /* depends_on */ std::span<const std::string_view>{},
    /* public_depends */ std::span<const std::string_view>{},
    /* private_depends */ std::span<const std::string_view>{},
    /* order_depends */ std::span<const std::string_view>{},
    /* required_binding_keys */ std::span<const std::string_view>{detail::kIsolationRequiredBindings},
    /* declared_capabilities */ std::span<const std::string_view>{detail::kIsolationDeclaredCapabilities},
    /* provides_ports */ std::span<const std::string_view>{detail::kIsolationProvidesPorts},
    /* requires_ports */ std::span<const std::string_view>{},
    /* optional_ports */ std::span<const std::string_view>{},
    /* core_facets */ std::span<const std::string_view>{detail::kIsolationCoreFacets},
    /* boot_phase */ 0u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{},
};

inline constexpr ModuleManifest kAnomaly = {
    /* id */ "anomaly",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ false,
    /* depends_on */ std::span<const std::string_view>{detail::kAnomalyDeps},
    /* public_depends */ std::span<const std::string_view>{detail::kAnomalyPublicDeps},
    /* private_depends */ std::span<const std::string_view>{},
    /* order_depends */ std::span<const std::string_view>{},
    /* required_binding_keys */ std::span<const std::string_view>{},
    /* declared_capabilities */ std::span<const std::string_view>{},
    /* provides_ports */ std::span<const std::string_view>{},
    /* requires_ports */ std::span<const std::string_view>{detail::kAnomalyRequiresPorts},
    /* optional_ports */ std::span<const std::string_view>{},
    /* core_facets */ std::span<const std::string_view>{detail::kAnomalyCoreFacets},
    /* boot_phase */ 1u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{},
};

inline constexpr ModuleManifest kRegistry = {
    /* id */ "registry",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ true,
    /* depends_on */ std::span<const std::string_view>{},
    /* public_depends */ std::span<const std::string_view>{},
    /* private_depends */ std::span<const std::string_view>{},
    /* order_depends */ std::span<const std::string_view>{},
    /* required_binding_keys */ std::span<const std::string_view>{},
    /* declared_capabilities */ std::span<const std::string_view>{},
    /* provides_ports */ std::span<const std::string_view>{detail::kRegistryProvidesPorts},
    /* requires_ports */ std::span<const std::string_view>{},
    /* optional_ports */ std::span<const std::string_view>{detail::kRegistryOptionalPorts},
    /* core_facets */ std::span<const std::string_view>{detail::kRegistryCoreFacets},
    /* boot_phase */ 0u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{},
};

inline constexpr ModuleManifest kNotePipeline = {
    /* id */ "note_pipeline",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ false,
    /* depends_on */ std::span<const std::string_view>{detail::kNotePipelineDeps},
    /* public_depends */ std::span<const std::string_view>{},
    /* private_depends */ std::span<const std::string_view>{detail::kNotePipelinePrivateDeps},
    /* order_depends */ std::span<const std::string_view>{},
    /* required_binding_keys */ std::span<const std::string_view>{detail::kNotePipelineRequiredBindings},
    /* declared_capabilities */ std::span<const std::string_view>{detail::kNotePipelineDeclaredCapabilities},
    /* provides_ports */ std::span<const std::string_view>{detail::kNotePipelineProvidesPorts},
    /* requires_ports */ std::span<const std::string_view>{},
    /* optional_ports */ std::span<const std::string_view>{},
    /* core_facets */ std::span<const std::string_view>{detail::kNotePipelineCoreFacets},
    /* boot_phase */ 0u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{},
};

inline constexpr ModuleManifest kStorage = {
    /* id */ "storage",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ true,
    /* depends_on */ std::span<const std::string_view>{},
    /* public_depends */ std::span<const std::string_view>{},
    /* private_depends */ std::span<const std::string_view>{},
    /* order_depends */ std::span<const std::string_view>{},
    /* required_binding_keys */ std::span<const std::string_view>{detail::kStorageRequiredBindings},
    /* declared_capabilities */ std::span<const std::string_view>{},
    /* provides_ports */ std::span<const std::string_view>{detail::kStorageProvidesPorts},
    /* requires_ports */ std::span<const std::string_view>{},
    /* optional_ports */ std::span<const std::string_view>{detail::kStorageOptionalPorts},
    /* core_facets */ std::span<const std::string_view>{detail::kStorageCoreFacets},
    /* boot_phase */ 0u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{},
};

inline constexpr ModuleManifest kNet = {
    /* id */ "net",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ true,
    /* depends_on */ std::span<const std::string_view>{detail::kNetDeps},
    /* public_depends */ std::span<const std::string_view>{},
    /* private_depends */ std::span<const std::string_view>{detail::kNetPrivateDeps},
    /* order_depends */ std::span<const std::string_view>{},
    /* required_binding_keys */ std::span<const std::string_view>{detail::kNetRequiredBindings},
    /* declared_capabilities */ std::span<const std::string_view>{detail::kNetDeclaredCapabilities},
    /* provides_ports */ std::span<const std::string_view>{},
    /* requires_ports */ std::span<const std::string_view>{detail::kNetRequiresPorts},
    /* optional_ports */ std::span<const std::string_view>{},
    /* core_facets */ std::span<const std::string_view>{detail::kNetCoreFacets},
    /* boot_phase */ 1u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{},
};

inline constexpr ModuleManifest kUiBridge = {
    /* id */ "ui_bridge",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ true,
    /* depends_on */ std::span<const std::string_view>{detail::kUiBridgeDeps},
    /* public_depends */ std::span<const std::string_view>{},
    /* private_depends */ std::span<const std::string_view>{},
    /* order_depends */ std::span<const std::string_view>{detail::kUiBridgeOrderDeps},
    /* required_binding_keys */ std::span<const std::string_view>{detail::kUiBridgeRequiredBindings},
    /* declared_capabilities */ std::span<const std::string_view>{detail::kUiBridgeDeclaredCapabilities},
    /* provides_ports */ std::span<const std::string_view>{detail::kUiBridgeProvidesPorts},
    /* requires_ports */ std::span<const std::string_view>{},
    /* optional_ports */ std::span<const std::string_view>{},
    /* core_facets */ std::span<const std::string_view>{detail::kUiBridgeCoreFacets},
    /* boot_phase */ 0u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{},
};

inline constexpr ModuleManifest kDirectorTick = {
    /* id */ "director_tick",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ true,
    /* depends_on */ std::span<const std::string_view>{detail::kDirectorTickDeps},
    /* public_depends */ std::span<const std::string_view>{},
    /* private_depends */ std::span<const std::string_view>{},
    /* order_depends */ std::span<const std::string_view>{detail::kDirectorTickOrderDeps},
    /* required_binding_keys */ std::span<const std::string_view>{detail::kDirectorTickRequiredBindings},
    /* declared_capabilities */ std::span<const std::string_view>{},
    /* provides_ports */ std::span<const std::string_view>{},
    /* requires_ports */ std::span<const std::string_view>{},
    /* optional_ports */ std::span<const std::string_view>{},
    /* core_facets */ std::span<const std::string_view>{detail::kDirectorTickCoreFacets},
    /* boot_phase */ 0u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{},
};

inline constexpr ModuleManifest kIpc = {
    /* id */ "ipc",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ true,
    /* depends_on */ std::span<const std::string_view>{detail::kIpcDeps},
    /* public_depends */ std::span<const std::string_view>{},
    /* private_depends */ std::span<const std::string_view>{},
    /* order_depends */ std::span<const std::string_view>{detail::kIpcOrderDeps},
    /* required_binding_keys */ std::span<const std::string_view>{},
    /* declared_capabilities */ std::span<const std::string_view>{},
    /* provides_ports */ std::span<const std::string_view>{},
    /* requires_ports */ std::span<const std::string_view>{},
    /* optional_ports */ std::span<const std::string_view>{},
    /* core_facets */ std::span<const std::string_view>{},
    /* boot_phase */ 2u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{},
};

inline constexpr ModuleManifest kPlatformBridge = {
    /* id */ "platform_bridge",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ true,
    /* depends_on */ std::span<const std::string_view>{detail::kPlatformBridgeDeps},
    /* public_depends */ std::span<const std::string_view>{},
    /* private_depends */ std::span<const std::string_view>{},
    /* order_depends */ std::span<const std::string_view>{detail::kPlatformBridgeOrderDeps},
    /* required_binding_keys */ std::span<const std::string_view>{},
    /* declared_capabilities */ std::span<const std::string_view>{detail::kPlatformBridgeDeclaredCapabilities},
    /* provides_ports */ std::span<const std::string_view>{detail::kPlatformBridgeProvidesPorts},
    /* requires_ports */ std::span<const std::string_view>{},
    /* optional_ports */ std::span<const std::string_view>{},
    /* core_facets */ std::span<const std::string_view>{detail::kPlatformBridgeCoreFacets},
    /* boot_phase */ 0u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{},
};

inline constexpr ModuleManifest kSceneLifecycle = {
    /* id */ "scene_lifecycle",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ true,
    /* depends_on */ std::span<const std::string_view>{detail::kSceneLifecycleDeps},
    /* public_depends */ std::span<const std::string_view>{detail::kSceneLifecyclePublicDeps},
    /* private_depends */ std::span<const std::string_view>{},
    /* order_depends */ std::span<const std::string_view>{},
    /* required_binding_keys */ std::span<const std::string_view>{detail::kSceneLifecycleRequiredBindings},
    /* declared_capabilities */ std::span<const std::string_view>{detail::kSceneLifecycleDeclaredCapabilities},
    /* provides_ports */ std::span<const std::string_view>{detail::kSceneLifecycleProvidesPorts},
    /* requires_ports */ std::span<const std::string_view>{detail::kSceneLifecycleRequiresPorts},
    /* optional_ports */ std::span<const std::string_view>{detail::kSceneLifecycleOptionalPorts},
    /* core_facets */ std::span<const std::string_view>{detail::kSceneLifecycleCoreFacets},
    /* boot_phase */ 0u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{},
};

inline constexpr ModuleManifest kTelemetry = {
    /* id */ "telemetry",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ false,
    /* depends_on */ std::span<const std::string_view>{detail::kTelemetryDeps},
    /* public_depends */ std::span<const std::string_view>{},
    /* private_depends */ std::span<const std::string_view>{detail::kTelemetryPrivateDeps},
    /* order_depends */ std::span<const std::string_view>{detail::kTelemetryOrderDeps},
    /* required_binding_keys */ std::span<const std::string_view>{detail::kTelemetryRequiredBindings},
    /* declared_capabilities */ std::span<const std::string_view>{detail::kTelemetryDeclaredCapabilities},
    /* provides_ports */ std::span<const std::string_view>{detail::kTelemetryProvidesPorts},
    /* requires_ports */ std::span<const std::string_view>{},
    /* optional_ports */ std::span<const std::string_view>{},
    /* core_facets */ std::span<const std::string_view>{detail::kTelemetryCoreFacets},
    /* boot_phase */ 1u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{},
};

inline constexpr ModuleManifest kTouch = {
    /* id */ "touch",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ true,
    /* depends_on */ std::span<const std::string_view>{detail::kTouchDeps},
    /* public_depends */ std::span<const std::string_view>{detail::kTouchPublicDeps},
    /* private_depends */ std::span<const std::string_view>{},
    /* order_depends */ std::span<const std::string_view>{},
    /* required_binding_keys */ std::span<const std::string_view>{detail::kTouchRequiredBindings},
    /* declared_capabilities */ std::span<const std::string_view>{detail::kTouchDeclaredCapabilities},
    /* provides_ports */ std::span<const std::string_view>{detail::kTouchProvidesPorts},
    /* requires_ports */ std::span<const std::string_view>{detail::kTouchRequiresPorts},
    /* optional_ports */ std::span<const std::string_view>{detail::kTouchOptionalPorts},
    /* core_facets */ std::span<const std::string_view>{detail::kTouchCoreFacets},
    /* boot_phase */ 0u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{detail::kTouchCapabilityBindings},
};

inline constexpr ModuleManifest kVfs = {
    /* id */ "vfs",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ true,
    /* depends_on */ std::span<const std::string_view>{detail::kVfsDeps},
    /* public_depends */ std::span<const std::string_view>{},
    /* private_depends */ std::span<const std::string_view>{detail::kVfsPrivateDeps},
    /* order_depends */ std::span<const std::string_view>{detail::kVfsOrderDeps},
    /* required_binding_keys */ std::span<const std::string_view>{},
    /* declared_capabilities */ std::span<const std::string_view>{detail::kVfsDeclaredCapabilities},
    /* provides_ports */ std::span<const std::string_view>{detail::kVfsProvidesPorts},
    /* requires_ports */ std::span<const std::string_view>{},
    /* optional_ports */ std::span<const std::string_view>{detail::kVfsOptionalPorts},
    /* core_facets */ std::span<const std::string_view>{detail::kVfsCoreFacets},
    /* boot_phase */ 0u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{},
};

inline constexpr ModuleManifest kAudio = {
    /* id */ "audio",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ false,
    /* depends_on */ std::span<const std::string_view>{detail::kAudioDeps},
    /* public_depends */ std::span<const std::string_view>{},
    /* private_depends */ std::span<const std::string_view>{detail::kAudioPrivateDeps},
    /* order_depends */ std::span<const std::string_view>{detail::kAudioOrderDeps},
    /* required_binding_keys */ std::span<const std::string_view>{},
    /* declared_capabilities */ std::span<const std::string_view>{detail::kAudioDeclaredCapabilities},
    /* provides_ports */ std::span<const std::string_view>{detail::kAudioProvidesPorts},
    /* requires_ports */ std::span<const std::string_view>{},
    /* optional_ports */ std::span<const std::string_view>{detail::kAudioOptionalPorts},
    /* core_facets */ std::span<const std::string_view>{detail::kAudioCoreFacets},
    /* boot_phase */ 0u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{detail::kAudioCapabilityBindings},
};

inline constexpr ModuleManifest kCatalog = {
    /* id */ "catalog",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ true,
    /* depends_on */ std::span<const std::string_view>{detail::kCatalogDeps},
    /* public_depends */ std::span<const std::string_view>{detail::kCatalogPublicDeps},
    /* private_depends */ std::span<const std::string_view>{detail::kCatalogPrivateDeps},
    /* order_depends */ std::span<const std::string_view>{},
    /* required_binding_keys */ std::span<const std::string_view>{},
    /* declared_capabilities */ std::span<const std::string_view>{},
    /* provides_ports */ std::span<const std::string_view>{detail::kCatalogProvidesPorts},
    /* requires_ports */ std::span<const std::string_view>{detail::kCatalogRequiresPorts},
    /* optional_ports */ std::span<const std::string_view>{detail::kCatalogOptionalPorts},
    /* core_facets */ std::span<const std::string_view>{detail::kCatalogCoreFacets},
    /* boot_phase */ 0u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{},
};

inline constexpr ModuleManifest kChartPipeline = {
    /* id */ "chart_pipeline",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ false,
    /* depends_on */ std::span<const std::string_view>{detail::kChartPipelineDeps},
    /* public_depends */ std::span<const std::string_view>{detail::kChartPipelinePublicDeps},
    /* private_depends */ std::span<const std::string_view>{detail::kChartPipelinePrivateDeps},
    /* order_depends */ std::span<const std::string_view>{},
    /* required_binding_keys */ std::span<const std::string_view>{detail::kChartPipelineRequiredBindings},
    /* declared_capabilities */ std::span<const std::string_view>{detail::kChartPipelineDeclaredCapabilities},
    /* provides_ports */ std::span<const std::string_view>{detail::kChartPipelineProvidesPorts},
    /* requires_ports */ std::span<const std::string_view>{detail::kChartPipelineRequiresPorts},
    /* optional_ports */ std::span<const std::string_view>{detail::kChartPipelineOptionalPorts},
    /* core_facets */ std::span<const std::string_view>{detail::kChartPipelineCoreFacets},
    /* boot_phase */ 1u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{},
};

inline constexpr ModuleManifest kLifecycleHooks = {
    /* id */ "lifecycle_hooks",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ true,
    /* depends_on */ std::span<const std::string_view>{detail::kLifecycleHooksDeps},
    /* public_depends */ std::span<const std::string_view>{},
    /* private_depends */ std::span<const std::string_view>{},
    /* order_depends */ std::span<const std::string_view>{detail::kLifecycleHooksOrderDeps},
    /* required_binding_keys */ std::span<const std::string_view>{detail::kLifecycleHooksRequiredBindings},
    /* declared_capabilities */ std::span<const std::string_view>{},
    /* provides_ports */ std::span<const std::string_view>{},
    /* requires_ports */ std::span<const std::string_view>{},
    /* optional_ports */ std::span<const std::string_view>{},
    /* core_facets */ std::span<const std::string_view>{detail::kLifecycleHooksCoreFacets},
    /* boot_phase */ 0u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{},
};

inline constexpr ModuleManifest kLiveCatalog = {
    /* id */ "live_catalog",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ true,
    /* depends_on */ std::span<const std::string_view>{detail::kLiveCatalogDeps},
    /* public_depends */ std::span<const std::string_view>{},
    /* private_depends */ std::span<const std::string_view>{detail::kLiveCatalogPrivateDeps},
    /* order_depends */ std::span<const std::string_view>{detail::kLiveCatalogOrderDeps},
    /* required_binding_keys */ std::span<const std::string_view>{detail::kLiveCatalogRequiredBindings},
    /* declared_capabilities */ std::span<const std::string_view>{detail::kLiveCatalogDeclaredCapabilities},
    /* provides_ports */ std::span<const std::string_view>{},
    /* requires_ports */ std::span<const std::string_view>{detail::kLiveCatalogRequiresPorts},
    /* optional_ports */ std::span<const std::string_view>{detail::kLiveCatalogOptionalPorts},
    /* core_facets */ std::span<const std::string_view>{detail::kLiveCatalogCoreFacets},
    /* boot_phase */ 0u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{detail::kLiveCatalogCapabilityBindings},
};

inline constexpr ModuleManifest kTiming = {
    /* id */ "timing",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ false,
    /* depends_on */ std::span<const std::string_view>{detail::kTimingDeps},
    /* public_depends */ std::span<const std::string_view>{},
    /* private_depends */ std::span<const std::string_view>{detail::kTimingPrivateDeps},
    /* order_depends */ std::span<const std::string_view>{},
    /* required_binding_keys */ std::span<const std::string_view>{detail::kTimingRequiredBindings},
    /* declared_capabilities */ std::span<const std::string_view>{detail::kTimingDeclaredCapabilities},
    /* provides_ports */ std::span<const std::string_view>{detail::kTimingProvidesPorts},
    /* requires_ports */ std::span<const std::string_view>{detail::kTimingRequiresPorts},
    /* optional_ports */ std::span<const std::string_view>{detail::kTimingOptionalPorts},
    /* core_facets */ std::span<const std::string_view>{detail::kTimingCoreFacets},
    /* boot_phase */ 1u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{},
};

inline constexpr ModuleManifest kGameplay = {
    /* id */ "gameplay",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ false,
    /* depends_on */ std::span<const std::string_view>{detail::kGameplayDeps},
    /* public_depends */ std::span<const std::string_view>{detail::kGameplayPublicDeps},
    /* private_depends */ std::span<const std::string_view>{detail::kGameplayPrivateDeps},
    /* order_depends */ std::span<const std::string_view>{},
    /* required_binding_keys */ std::span<const std::string_view>{detail::kGameplayRequiredBindings},
    /* declared_capabilities */ std::span<const std::string_view>{detail::kGameplayDeclaredCapabilities},
    /* provides_ports */ std::span<const std::string_view>{detail::kGameplayProvidesPorts},
    /* requires_ports */ std::span<const std::string_view>{detail::kGameplayRequiresPorts},
    /* optional_ports */ std::span<const std::string_view>{detail::kGameplayOptionalPorts},
    /* core_facets */ std::span<const std::string_view>{detail::kGameplayCoreFacets},
    /* boot_phase */ 1u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{detail::kGameplayCapabilityBindings},
};

inline constexpr ModuleManifest kGfx = {
    /* id */ "gfx",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ true,
    /* depends_on */ std::span<const std::string_view>{detail::kGfxDeps},
    /* public_depends */ std::span<const std::string_view>{},
    /* private_depends */ std::span<const std::string_view>{detail::kGfxPrivateDeps},
    /* order_depends */ std::span<const std::string_view>{},
    /* required_binding_keys */ std::span<const std::string_view>{detail::kGfxRequiredBindings},
    /* declared_capabilities */ std::span<const std::string_view>{detail::kGfxDeclaredCapabilities},
    /* provides_ports */ std::span<const std::string_view>{detail::kGfxProvidesPorts},
    /* requires_ports */ std::span<const std::string_view>{},
    /* optional_ports */ std::span<const std::string_view>{detail::kGfxOptionalPorts},
    /* core_facets */ std::span<const std::string_view>{detail::kGfxCoreFacets},
    /* boot_phase */ 1u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{},
};

inline constexpr ModuleManifest kInputPipeline = {
    /* id */ "input_pipeline",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ false,
    /* depends_on */ std::span<const std::string_view>{detail::kInputPipelineDeps},
    /* public_depends */ std::span<const std::string_view>{detail::kInputPipelinePublicDeps},
    /* private_depends */ std::span<const std::string_view>{detail::kInputPipelinePrivateDeps},
    /* order_depends */ std::span<const std::string_view>{},
    /* required_binding_keys */ std::span<const std::string_view>{detail::kInputPipelineRequiredBindings},
    /* declared_capabilities */ std::span<const std::string_view>{detail::kInputPipelineDeclaredCapabilities},
    /* provides_ports */ std::span<const std::string_view>{},
    /* requires_ports */ std::span<const std::string_view>{detail::kInputPipelineRequiresPorts},
    /* optional_ports */ std::span<const std::string_view>{detail::kInputPipelineOptionalPorts},
    /* core_facets */ std::span<const std::string_view>{detail::kInputPipelineCoreFacets},
    /* boot_phase */ 1u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{},
};

inline constexpr ModuleManifest kSongSelect = {
    /* id */ "song_select",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ true,
    /* depends_on */ std::span<const std::string_view>{detail::kSongSelectDeps},
    /* public_depends */ std::span<const std::string_view>{detail::kSongSelectPublicDeps},
    /* private_depends */ std::span<const std::string_view>{detail::kSongSelectPrivateDeps},
    /* order_depends */ std::span<const std::string_view>{},
    /* required_binding_keys */ std::span<const std::string_view>{detail::kSongSelectRequiredBindings},
    /* declared_capabilities */ std::span<const std::string_view>{detail::kSongSelectDeclaredCapabilities},
    /* provides_ports */ std::span<const std::string_view>{detail::kSongSelectProvidesPorts},
    /* requires_ports */ std::span<const std::string_view>{detail::kSongSelectRequiresPorts},
    /* optional_ports */ std::span<const std::string_view>{detail::kSongSelectOptionalPorts},
    /* core_facets */ std::span<const std::string_view>{detail::kSongSelectCoreFacets},
    /* boot_phase */ 1u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{},
};

inline constexpr ModuleManifest kI18nTheme = {
    /* id */ "i18n_theme",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ true,
    /* depends_on */ std::span<const std::string_view>{detail::kI18nThemeDeps},
    /* public_depends */ std::span<const std::string_view>{detail::kI18nThemePublicDeps},
    /* private_depends */ std::span<const std::string_view>{detail::kI18nThemePrivateDeps},
    /* order_depends */ std::span<const std::string_view>{},
    /* required_binding_keys */ std::span<const std::string_view>{detail::kI18nThemeRequiredBindings},
    /* declared_capabilities */ std::span<const std::string_view>{detail::kI18nThemeDeclaredCapabilities},
    /* provides_ports */ std::span<const std::string_view>{},
    /* requires_ports */ std::span<const std::string_view>{},
    /* optional_ports */ std::span<const std::string_view>{detail::kI18nThemeOptionalPorts},
    /* core_facets */ std::span<const std::string_view>{detail::kI18nThemeCoreFacets},
    /* boot_phase */ 1u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{},
};

inline constexpr ModuleManifest kWebview = {
    /* id */ "webview",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ true,
    /* depends_on */ std::span<const std::string_view>{detail::kWebviewDeps},
    /* public_depends */ std::span<const std::string_view>{},
    /* private_depends */ std::span<const std::string_view>{},
    /* order_depends */ std::span<const std::string_view>{detail::kWebviewOrderDeps},
    /* required_binding_keys */ std::span<const std::string_view>{},
    /* declared_capabilities */ std::span<const std::string_view>{detail::kWebviewDeclaredCapabilities},
    /* provides_ports */ std::span<const std::string_view>{detail::kWebviewProvidesPorts},
    /* requires_ports */ std::span<const std::string_view>{},
    /* optional_ports */ std::span<const std::string_view>{},
    /* core_facets */ std::span<const std::string_view>{detail::kWebviewCoreFacets},
    /* boot_phase */ 0u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{},
};

inline constexpr ModuleManifest kNativeMenu = {
    /* id */ "native_menu",
    /* kind */ ModuleKind::Kernel,
    /* group */ "",
    /* required_in_safe_mode */ true,
    /* depends_on */ std::span<const std::string_view>{detail::kNativeMenuDeps},
    /* public_depends */ std::span<const std::string_view>{detail::kNativeMenuPublicDeps},
    /* private_depends */ std::span<const std::string_view>{detail::kNativeMenuPrivateDeps},
    /* order_depends */ std::span<const std::string_view>{},
    /* required_binding_keys */ std::span<const std::string_view>{detail::kNativeMenuRequiredBindings},
    /* declared_capabilities */ std::span<const std::string_view>{detail::kNativeMenuDeclaredCapabilities},
    /* provides_ports */ std::span<const std::string_view>{},
    /* requires_ports */ std::span<const std::string_view>{detail::kNativeMenuRequiresPorts},
    /* optional_ports */ std::span<const std::string_view>{detail::kNativeMenuOptionalPorts},
    /* core_facets */ std::span<const std::string_view>{detail::kNativeMenuCoreFacets},
    /* boot_phase */ 1u,
    /* capability_binding_keys */ std::span<const CapabilityBindingSpec>{},
};

inline constexpr size_t kKernelModuleCount = 28;
inline constexpr size_t kExtensionModuleCount = 0;
inline constexpr std::array<const ModuleManifest*, 28> kAllManifests = {
    &kCAbiBridge,
    &kIsolation,
    &kAnomaly,
    &kRegistry,
    &kNotePipeline,
    &kStorage,
    &kNet,
    &kUiBridge,
    &kDirectorTick,
    &kIpc,
    &kPlatformBridge,
    &kSceneLifecycle,
    &kTelemetry,
    &kTouch,
    &kVfs,
    &kAudio,
    &kCatalog,
    &kChartPipeline,
    &kLifecycleHooks,
    &kLiveCatalog,
    &kTiming,
    &kGameplay,
    &kGfx,
    &kInputPipeline,
    &kSongSelect,
    &kI18nTheme,
    &kWebview,
    &kNativeMenu,
};

[[nodiscard]] constexpr const ModuleManifest* find_module_manifest(std::string_view id) noexcept {
    for (const ModuleManifest* m : kAllManifests) {
        if (m->id == id) return m;
    }
    return nullptr;
}

[[nodiscard]] constexpr std::span<const std::string_view> find_capability_binding_keys(
    const ModuleManifest& m, std::string_view capability) noexcept {
    for (const auto& spec : m.capability_binding_keys) {
        if (spec.capability == capability) return spec.required_binding_keys;
    }
    return {};
}

} // namespace manifests
} // namespace ark::runtime
