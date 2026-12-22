#include "kitfs/RecycleBin.hpp"
#include <gio/gio.h>
#include <algorithm>
#include <cstring>

namespace kitfs {
    namespace {
        struct ObjectDeleter {
            void operator()(gpointer object) const { g_object_unref(object); }
        };
        template <class T> using Object = std::unique_ptr<T, ObjectDeleter>;

        Error nativeError(GError *error) {
            const auto code = g_error_matches(error, G_IO_ERROR, G_IO_ERROR_EXISTS) ? ErrorCode::AlreadyExists
                              : g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND) ? ErrorCode::NotFound
                              : g_error_matches(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED)
                                  ? ErrorCode::PermissionDenied
                              : g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED)
                                  ? ErrorCode::UnsupportedOperation
                                  : ErrorCode::IoError;
            auto result = Error::make(code, error->message, error->code);
            g_error_free(error);
            return result;
        }

        Object<GFile> trashItem(const std::string &id) {
            // Only top-level native trash entries, never arbitrary URIs or descendants.
            if (!id.starts_with("trash:///") || id.size() == 9 ||
                id.find_first_of("/?#", 9) != std::string::npos)
                return {};
            Object<GFile> root(g_file_new_for_uri("trash:///"));
            Object<GFile> item(g_file_new_for_uri(id.c_str()));
            Object<GFile> parent(g_file_get_parent(item.get()));
            if (!parent || !g_file_equal(root.get(), parent.get()))
                return {};
            return item;
        }

        class GioRecycleBin final : public RecycleBin {
        public:
            RecycleBinCapabilities capabilities() const noexcept override {
                const auto *schemes = g_vfs_get_supported_uri_schemes(g_vfs_get_default());
                bool trash = false;
                for (auto scheme = schemes; scheme && *scheme; ++scheme)
                    if (std::strcmp(*scheme, "trash") == 0)
                        trash = true;
                return {true, trash};
            }

            Result<void> recycle(const std::filesystem::path &path) override {
                if (path.empty() || !path.is_absolute() || path.lexically_normal() == path.root_path())
                    return Error::make(ErrorCode::InvalidArgument,
                                       "Cannot recycle an empty, relative or root path");
                Object<GFile> file(g_file_new_for_path(path.c_str()));
                GError *error = nullptr;
                if (!g_file_trash(file.get(), nullptr, &error))
                    return nativeError(error);
                return Result<void>::success();
            }

            Result<std::vector<RecycledItem>> list() override {
                Object<GFile> root(g_file_new_for_uri("trash:///"));
                GError *error = nullptr;
                Object<GFileEnumerator> entries(g_file_enumerate_children(
                    root.get(), "standard::name,standard::display-name,standard::type,trash::orig-path",
                    G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, nullptr, &error));
                if (!entries)
                    return nativeError(error);
                std::vector<RecycledItem> result;
                while (true) {
                    Object<GFileInfo> info(g_file_enumerator_next_file(entries.get(), nullptr, &error));
                    if (!info)
                        break;
                    Object<GFile> item(g_file_get_child(root.get(), g_file_info_get_name(info.get())));
                    char *uri = g_file_get_uri(item.get());
                    const char *original =
                        g_file_info_get_attribute_byte_string(info.get(), "trash::orig-path");
                    char *displayPath = original ? g_filename_display_name(original) : nullptr;
                    result.push_back({uri, g_file_info_get_display_name(info.get()),
                                      displayPath ? displayPath : "",
                                      g_file_info_get_file_type(info.get()) == G_FILE_TYPE_DIRECTORY});
                    g_free(displayPath);
                    g_free(uri);
                }
                if (error)
                    return nativeError(error);
                std::sort(result.begin(), result.end(),
                          [](const auto &a, const auto &b) { return a.name < b.name; });
                return result;
            }

            Result<void> restore(const std::string &id) override {
                auto item = trashItem(id);
                if (!item)
                    return Error::make(ErrorCode::InvalidArgument, "Invalid native trash item");
                GError *error = nullptr;
                Object<GFileInfo> info(g_file_query_info(
                    item.get(), "trash::orig-path", G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, nullptr, &error));
                if (!info)
                    return nativeError(error);
                const char *original = g_file_info_get_attribute_byte_string(info.get(), "trash::orig-path");
                if (!original || !g_path_is_absolute(original))
                    return Error::make(ErrorCode::InvalidOperation,
                                       "The OS did not provide an original location");
                Object<GFile> destination(g_file_new_for_path(original));
                if (!g_file_move(item.get(), destination.get(), G_FILE_COPY_NOFOLLOW_SYMLINKS, nullptr,
                                 nullptr, nullptr, &error))
                    return nativeError(error);
                return Result<void>::success();
            }

            Result<void> deletePermanently(const std::string &id) override {
                auto item = trashItem(id);
                if (!item)
                    return Error::make(ErrorCode::InvalidArgument, "Invalid native trash item");
                GError *error = nullptr;
                if (!g_file_delete(item.get(), nullptr, &error))
                    return nativeError(error);
                return Result<void>::success();
            }
        };
    } // namespace

    std::shared_ptr<RecycleBin> createNativeRecycleBin() {
        return std::make_shared<GioRecycleBin>();
    }
} // namespace kitfs
