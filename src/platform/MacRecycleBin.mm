#include "kitfs/RecycleBin.hpp"
#import <Foundation/Foundation.h>

namespace kitfs {
    namespace {
        class MacRecycleBin final : public RecycleBin {
        public:
            RecycleBinCapabilities capabilities() const noexcept override { return {true, false}; }

            Result<void> recycle(const std::filesystem::path &path) override {
                if (path.empty() || !path.is_absolute() || path.lexically_normal() == path.root_path())
                    return Error::make(ErrorCode::InvalidArgument,
                                       "Cannot recycle an empty, relative or root path");
                @autoreleasepool {
                    NSString *filename = [[NSFileManager defaultManager]
                        stringWithFileSystemRepresentation:path.c_str()
                                                    length:path.native().size()];
                    if (!filename)
                        return Error::make(ErrorCode::InvalidArgument, "Invalid native filename");
                    NSError *error = nil;
                    if (![[NSFileManager defaultManager] trashItemAtURL:[NSURL fileURLWithPath:filename]
                                                       resultingItemURL:nil
                                                                  error:&error]) {
                        const char *message = error.localizedDescription.UTF8String;
                        return Error::make(ErrorCode::IoError,
                                           message ? message : "Could not move item to Trash",
                                           static_cast<int>(error.code));
                    }
                    return Result<void>::success();
                }
            }
        };
    } // namespace

    std::shared_ptr<RecycleBin> createNativeRecycleBin() {
        return std::make_shared<MacRecycleBin>();
    }
} // namespace kitfs
