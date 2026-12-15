#include "android_webview_jni.hpp"
#include "jni_utf8_string.hpp"

#include <cstring>
#include <functional>
#include <string>

#include "ark/core/hal.hpp"
#include "webview_service/webview_service.hpp"

namespace ark::android {

namespace {

JavaVM* g_webview_vm = nullptr;
jclass g_webview_bridge_cls = nullptr;
jclass g_platform_bridge_safe_area_cls = nullptr;

std::string from_jstring(JNIEnv* env, jstring js) {
    if (!env || !js) return {};
    const char* utf = env->GetStringUTFChars(js, nullptr);
    if (!utf) return {};
    std::string out(utf);
    env->ReleaseStringUTFChars(js, utf);
    return out;
}

static jobjectArray JNICALL ark_jni_webview_resolve_asset(JNIEnv* env, jclass /*cls*/, jlong handle, jstring jurl) {
    if (!env) return nullptr;
    const std::string url = from_jstring(env, jurl);
    runtime::WebViewAssetResponse resp;
    if (auto svc = runtime::WebViewService::acquire_callback_target()) {
        resp = svc->resolve_asset(static_cast<uint64_t>(handle), url);
    } else {
        resp.status_code = 503;
        resp.mime_type = "text/plain; charset=utf-8";
        resp.csp_header = runtime::WebViewService::strict_csp_header();
        resp.body = "WebViewService unavailable";
    }

    jclass obj_cls = env->FindClass("java/lang/Object");
    if (env->ExceptionCheck() || !obj_cls) {
        env->ExceptionClear();
        return nullptr;
    }
    jobjectArray arr = env->NewObjectArray(4, obj_cls, nullptr);
    env->DeleteLocalRef(obj_cls);
    if (env->ExceptionCheck() || !arr) {
        env->ExceptionClear();
        return nullptr;
    }

    jclass int_cls = env->FindClass("java/lang/Integer");
    if (!env->ExceptionCheck() && int_cls) {
        jmethodID value_of = env->GetStaticMethodID(int_cls, "valueOf", "(I)Ljava/lang/Integer;");
        if (!env->ExceptionCheck() && value_of) {
            jobject boxed = env->CallStaticObjectMethod(int_cls, value_of, static_cast<jint>(resp.status_code));
            if (!env->ExceptionCheck() && boxed) {
                env->SetObjectArrayElement(arr, 0, boxed);
                env->DeleteLocalRef(boxed);
            }
        }
        env->DeleteLocalRef(int_cls);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();

    jstring jmime = new_jni_utf8_string(env, resp.mime_type);
    jstring jcsp = new_jni_utf8_string(env, resp.csp_header);
    if (jmime) {
        env->SetObjectArrayElement(arr, 1, jmime);
        env->DeleteLocalRef(jmime);
    }
    if (jcsp) {
        env->SetObjectArrayElement(arr, 2, jcsp);
        env->DeleteLocalRef(jcsp);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();

    const jsize blen = static_cast<jsize>(resp.body.size());
    jbyteArray jbody = env->NewByteArray(blen);
    if (!env->ExceptionCheck() && jbody) {
        if (blen > 0) {
            env->SetByteArrayRegion(jbody, 0, blen, reinterpret_cast<const jbyte*>(resp.body.data()));
        }
        env->SetObjectArrayElement(arr, 3, jbody);
        env->DeleteLocalRef(jbody);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    return arr;
}

static void JNICALL ark_jni_webview_on_message(JNIEnv* env, jclass /*cls*/, jlong handle, jstring raw_json) {
    auto svc = runtime::WebViewService::acquire_callback_target();
    if (!svc) return;
    svc->post_js_message(static_cast<uint64_t>(handle), from_jstring(env, raw_json));
}

static void JNICALL ark_jni_webview_on_closed(JNIEnv* env, jclass /*cls*/, jlong handle, jstring reason) {
    auto svc = runtime::WebViewService::acquire_callback_target();
    if (!svc) return;
    svc->post_closed(static_cast<uint64_t>(handle), from_jstring(env, reason));
}

static void JNICALL ark_jni_webview_on_back_pressed(JNIEnv* /*env*/, jclass /*cls*/, jlong handle) {
    auto svc = runtime::WebViewService::acquire_callback_target();
    if (!svc) return;
    svc->post_back_pressed(static_cast<uint64_t>(handle));
}

static void JNICALL ark_jni_webview_on_render_process_gone(JNIEnv* /*env*/, jclass /*cls*/, jlong handle, jboolean crashed) {
    auto svc = runtime::WebViewService::acquire_callback_target();
    if (!svc) return;
    svc->post_render_process_gone(static_cast<uint64_t>(handle), crashed == JNI_TRUE);
}

void with_jni(const std::function<void(JNIEnv*)>& fn) {
    if (!g_webview_vm || !g_webview_bridge_cls) return;
    JNIEnv* jenv = nullptr;
    bool attached = false;
    if (g_webview_vm->GetEnv(reinterpret_cast<void**>(&jenv), JNI_VERSION_1_6) != JNI_OK) {
        if (g_webview_vm->AttachCurrentThread(&jenv, nullptr) != JNI_OK || !jenv) return;
        attached = true;
    }
    if (jenv->PushLocalFrame(32) == JNI_OK) {
        fn(jenv);
        jenv->PopLocalFrame(nullptr);
    }
    if (jenv->ExceptionCheck()) jenv->ExceptionClear();
    if (attached) g_webview_vm->DetachCurrentThread();
}

} // namespace

void try_bind_webview_jni(JavaVM* vm, runtime::WebViewService& service, core::ILogger* logger) {
    if (!vm) return;
    g_webview_vm = vm;

    JNIEnv* env = nullptr;
    bool attached = false;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
        if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK || !env) return;
        attached = true;
    }

    jclass local_cls = env->FindClass("org/arkmodloader/bridge/ArkWebViewBridge");
    if (env->ExceptionCheck() || !local_cls) {
        env->ExceptionClear();
        if (logger) {
            logger->log(ARK_LOG_INFO, "WebView",
                        "Optional ArkWebViewBridge DEX class not packaged; WebView backend unavailable");
        }
        if (attached) vm->DetachCurrentThread();
        return;
    }

    static const JNINativeMethod kMethods[] = {
        {"nativeResolveAsset", "(JLjava/lang/String;)[Ljava/lang/Object;",
         reinterpret_cast<void*>(&ark_jni_webview_resolve_asset)},
        {"nativeOnWebMessage", "(JLjava/lang/String;)V",
         reinterpret_cast<void*>(&ark_jni_webview_on_message)},
        {"nativeOnClosed", "(JLjava/lang/String;)V",
         reinterpret_cast<void*>(&ark_jni_webview_on_closed)},
        {"nativeOnBackPressed", "(J)V",
         reinterpret_cast<void*>(&ark_jni_webview_on_back_pressed)},
        {"nativeOnRenderProcessGone", "(JZ)V",
         reinterpret_cast<void*>(&ark_jni_webview_on_render_process_gone)},
    };
    if (env->RegisterNatives(local_cls, kMethods, 5) != JNI_OK) {
        env->ExceptionClear();
        env->DeleteLocalRef(local_cls);
        if (logger) {
            logger->log(ARK_LOG_WARN, "WebView", "Failed registering ArkWebViewBridge JNI callbacks");
        }
        if (attached) vm->DetachCurrentThread();
        return;
    }

    if (g_webview_bridge_cls) {
        env->DeleteGlobalRef(g_webview_bridge_cls);
    }
    g_webview_bridge_cls = reinterpret_cast<jclass>(env->NewGlobalRef(local_cls));
    env->DeleteLocalRef(local_cls);

    if (jclass pb_cls = env->FindClass("org/arkmodloader/bridge/ArkPlatformBridge")) {
        if (g_platform_bridge_safe_area_cls) env->DeleteGlobalRef(g_platform_bridge_safe_area_cls);
        g_platform_bridge_safe_area_cls = reinterpret_cast<jclass>(env->NewGlobalRef(pb_cls));
        env->DeleteLocalRef(pb_cls);
    } else if (env->ExceptionCheck()) {
        env->ExceptionClear();
    }

    if (attached) vm->DetachCurrentThread();

    runtime::WebViewBackend backend;
    backend.open = [](const runtime::WebViewBackendOpenRequest& req, std::string& out_error) -> bool {
        bool ok = false;
        with_jni([&](JNIEnv* jenv) {
            jmethodID mid = jenv->GetStaticMethodID(
                g_webview_bridge_cls, "open",
                "(JLjava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;IFFZZZ)Z");
            if (jenv->ExceptionCheck() || !mid) {
                jenv->ExceptionClear();
                out_error = "ArkWebViewBridge.open method unavailable";
                return;
            }
            jstring jmod = new_jni_utf8_string(jenv, req.owner_mod_id);
            jstring jurl = new_jni_utf8_string(jenv, req.entry_url);
            jstring jtitle = new_jni_utf8_string(jenv, req.title);
            jstring jboot = new_jni_utf8_string(jenv, req.bootstrap_js);
            if (jenv->ExceptionCheck()) {
                jenv->ExceptionClear();
                out_error = "Failed allocating JNI strings for WebView.open";
                return;
            }
            const jboolean opened = jenv->CallStaticBooleanMethod(
                g_webview_bridge_cls, mid,
                static_cast<jlong>(req.handle),
                jmod, jurl, jtitle, jboot,
                static_cast<jint>(req.mode),
                static_cast<jfloat>(req.width_ratio),
                static_cast<jfloat>(req.height_ratio),
                req.transparent ? JNI_TRUE : JNI_FALSE,
                req.backdrop_dismiss ? JNI_TRUE : JNI_FALSE,
                req.close_on_back ? JNI_TRUE : JNI_FALSE);
            if (jenv->ExceptionCheck()) {
                jenv->ExceptionClear();
                out_error = "Exception in ArkWebViewBridge.open";
                return;
            }
            ok = (opened == JNI_TRUE);
            if (!ok) out_error = "Android Activity unavailable for WebView";
        });
        return ok;
    };

    backend.close = [](uint64_t handle) {
        with_jni([handle](JNIEnv* jenv) {
            if (jmethodID mid = jenv->GetStaticMethodID(g_webview_bridge_cls, "close", "(J)V")) {
                jenv->CallStaticVoidMethod(g_webview_bridge_cls, mid, static_cast<jlong>(handle));
            }
        });
    };

    backend.set_visible = [](uint64_t handle, bool visible) {
        with_jni([handle, visible](JNIEnv* jenv) {
            if (jmethodID mid = jenv->GetStaticMethodID(g_webview_bridge_cls, "setVisible", "(JZ)V")) {
                jenv->CallStaticVoidMethod(g_webview_bridge_cls, mid,
                                           static_cast<jlong>(handle), visible ? JNI_TRUE : JNI_FALSE);
            }
        });
    };

    backend.set_paused = [](uint64_t handle, bool paused) {
        with_jni([handle, paused](JNIEnv* jenv) {
            if (jmethodID mid = jenv->GetStaticMethodID(g_webview_bridge_cls, "setPaused", "(JZ)V")) {
                jenv->CallStaticVoidMethod(g_webview_bridge_cls, mid,
                                           static_cast<jlong>(handle), paused ? JNI_TRUE : JNI_FALSE);
            }
        });
    };

    backend.eval_js = [](uint64_t handle, const std::string& js_code) {
        with_jni([handle, &js_code](JNIEnv* jenv) {
            if (jmethodID mid = jenv->GetStaticMethodID(g_webview_bridge_cls, "evalJs", "(JLjava/lang/String;)V")) {
                jstring jcode = new_jni_utf8_string(jenv, js_code);
                if (!jenv->ExceptionCheck() && jcode) {
                    jenv->CallStaticVoidMethod(g_webview_bridge_cls, mid, static_cast<jlong>(handle), jcode);
                }
            }
        });
    };

    backend.reload = [](uint64_t handle) {
        with_jni([handle](JNIEnv* jenv) {
            if (jmethodID mid = jenv->GetStaticMethodID(g_webview_bridge_cls, "reload", "(J)V")) {
                jenv->CallStaticVoidMethod(g_webview_bridge_cls, mid, static_cast<jlong>(handle));
            }
        });
    };

    backend.get_safe_area = []() -> runtime::WebViewSafeAreaInsets {
        runtime::WebViewSafeAreaInsets out{};
        if (!g_platform_bridge_safe_area_cls) return out;
        with_jni([&](JNIEnv* jenv) {
            jmethodID mid = jenv->GetStaticMethodID(
                g_platform_bridge_safe_area_cls, "getSafeAreaInsetsNormalized", "()[F");
            if (jenv->ExceptionCheck() || !mid) {
                jenv->ExceptionClear();
                return;
            }
            auto arr = static_cast<jfloatArray>(jenv->CallStaticObjectMethod(g_platform_bridge_safe_area_cls, mid));
            if (jenv->ExceptionCheck() || !arr) {
                jenv->ExceptionClear();
                return;
            }
            if (jenv->GetArrayLength(arr) >= 4) {
                jfloat vals[4]{};
                jenv->GetFloatArrayRegion(arr, 0, 4, vals);
                if (!jenv->ExceptionCheck()) {
                    out.top = vals[0];
                    out.bottom = vals[1];
                    out.left = vals[2];
                    out.right = vals[3];
                }
            }
        });
        return out;
    };

    backend.read_host_bundle_asset = [](std::string_view rel_path, std::string& out_bytes) -> bool {
        bool ok = false;
        with_jni([&](JNIEnv* jenv) {
            jmethodID mid = jenv->GetStaticMethodID(
                g_webview_bridge_cls, "readApkAssetBytes", "(Ljava/lang/String;)[B");
            if (jenv->ExceptionCheck() || !mid) {
                jenv->ExceptionClear();
                return;
            }
            jstring jpath = new_jni_utf8_string(jenv, rel_path);
            if (jenv->ExceptionCheck() || !jpath) return;
            auto arr = static_cast<jbyteArray>(jenv->CallStaticObjectMethod(g_webview_bridge_cls, mid, jpath));
            if (jenv->ExceptionCheck() || !arr) {
                jenv->ExceptionClear();
                return;
            }
            const jsize len = jenv->GetArrayLength(arr);
            if (len >= 0 && static_cast<size_t>(len) <= runtime::WebViewService::kMaxVfsMediaBytes) {
                out_bytes.resize(static_cast<size_t>(len));
                if (len > 0) {
                    jenv->GetByteArrayRegion(arr, 0, len, reinterpret_cast<jbyte*>(out_bytes.data()));
                }
                if (!jenv->ExceptionCheck()) ok = true;
            }
        });
        return ok;
    };

    service.bind_backend(std::move(backend));
    if (logger) {
        logger->log(ARK_LOG_INFO, "WebView", "Bound Android ArkWebViewBridge JNI backend");
    }
}

} // namespace ark::android
