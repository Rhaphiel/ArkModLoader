#pragma once

#include <filesystem>
#include <memory>
#include <string>

#include "extensions/first_party_extensions.hpp"
#include "host/runtime_host.hpp"
#include "support/test_dso.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_nodes.hpp"

namespace ark::tests {

struct TestRuntimeConfigOptions {
    bool with_extensions = false;
    bool open_extension_dsos = false;
    bool with_mock_node_ops = true;
    bool writable_vtable_hooks = true;
    bool allow_storage_directories = false;
    bool auto_provision_builtin_manager = false;
    std::string platform = "host-test";
    MockNodeOps** out_ops = nullptr;
    std::unique_ptr<core::IBinaryImage> image;
};

inline runtime::RuntimeHostConfig make_test_runtime_config(const std::filesystem::path& root,
                                                           TestRuntimeConfigOptions opts = {}) {
    runtime::RuntimeHostConfig cfg;
    if (opts.with_extensions) {
        runtime::configure_first_party_extensions(cfg);
        if (opts.open_extension_dsos && !cfg.open_first_party_extension) {
            cfg.open_first_party_extension = make_test_first_party_dso_opener();
        }
    }
    cfg.platform = std::move(opts.platform);
    cfg.base_files_dir = root.generic_string();
    cfg.auto_provision_builtin_manager = opts.auto_provision_builtin_manager;
    cfg.image = opts.image ? std::move(opts.image) : std::make_unique<DummyBinaryImage>();
    if (opts.writable_vtable_hooks) {
        cfg.hook_backend = std::make_unique<WritableVTableHookBackend>();
    } else {
        cfg.hook_backend = std::make_unique<NullHookBackend>();
    }
    cfg.logger = std::make_unique<ConsoleLogger>();
    cfg.storage = std::make_unique<TempDirectoryStorage>(root, opts.allow_storage_directories);
    if (opts.with_mock_node_ops) {
        MockNodeOps** out_ops = opts.out_ops;
        cfg.create_node_ops = [out_ops](const core::IBinaryImage&, core::ILogger*,
                                        const core::RttiResolver*) {
            auto ops = std::make_unique<MockNodeOps>();
            if (out_ops) *out_ops = ops.get();
            return ops;
        };
    }
    return cfg;
}

} // namespace ark::tests
