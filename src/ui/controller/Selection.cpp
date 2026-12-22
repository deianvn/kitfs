#include "kitfs/ui/BrowserController.hpp"

namespace kitfs::ui {

    bool BrowserController::isUriSelected(const std::string& uri) const {
        return selectedUris.find(uri) != selectedUris.end();
    }

    bool BrowserController::isUriInCutClipboard(const std::string& uri) const {
        if (clip.mode != ClipboardMode::Cut)
            return false;
        for (const auto& item : clip.items) {
            if (item.toString(false) == uri)
                return true;
        }
        return false;
    }

    std::optional<std::string> BrowserController::previewCopyPathTarget() const {
        if (atRecycleBin) return std::nullopt;
        auto formatUriPath = [](const Uri& u) -> std::string {
            if (auto local = u.toLocalPath(); local.has_value()) {
                return local->string();
            }
            return u.withoutCredentials().toString(false);
        };

        if (atSourcesRoot) {
            const auto* row = focusedRow();
            if (row && !row->uri.empty()) {
                if (auto parsed = Uri::parse(row->uri); parsed.ok()) {
                    return formatUriPath(*parsed);
                }
            }
            return std::nullopt;
        }

        if (!currentDir.isValid())
            return std::nullopt;

        const auto* row = focusedRow();
        if (row && row->kind == BrowserRow::Kind::Entry && !row->uri.empty()) {
            if (auto parsed = Uri::parse(row->uri); parsed.ok()) {
                return formatUriPath(*parsed);
            }
        }
        return formatUriPath(currentDir);
    }

    bool BrowserController::copyFocusedPath() {
        if (!allowsAction(ActionKind::CopyPath)) return false;
        auto target = previewCopyPathTarget();
        if (!target.has_value() || target->empty()) {
            setToast(StatusToast::Severity::Warning, "No path available to copy");
            return false;
        }
        if (callbacks.onCopyPathToClipboard && !callbacks.onCopyPathToClipboard(*target)) {
            setToast(StatusToast::Severity::Error, "Could not copy path to clipboard");
            return false;
        }
        lastCopiedPathText = *target;
        setToast(StatusToast::Severity::Success, "Copied path: " + lastCopiedPathText);
        return true;
    }

    std::optional<Uri> BrowserController::previewFavouriteTarget() const {
        if (atRecycleBin) return std::nullopt;
        if (atSourcesRoot) {
            const auto* row = focusedRow();
            if (row && (row->kind == BrowserRow::Kind::FavouriteFolder ||
                        row->kind == BrowserRow::Kind::MountRoot ||
                        row->kind == BrowserRow::Kind::DiscoveredServer)) {
                if (auto parsed = Uri::parse(row->uri); parsed.ok()) {
                    return parsed->withoutCredentials();
                }
            }
            return std::nullopt;
        }
        if (!currentDir.isValid())
            return std::nullopt;
        const auto* row = focusedRow();
        if (row && row->kind == BrowserRow::Kind::Entry && row->entry.isDirectory()) {
            if (auto parsed = Uri::parse(row->uri); parsed.ok()) {
                return parsed->withoutCredentials();
            }
        }
        return currentDir.withoutCredentials();
    }

    bool BrowserController::isFavouriteTargetSaved() const {
        auto target = previewFavouriteTarget();
        return target.has_value() && fs.favourites().isFavourite(*target);
    }

    bool BrowserController::toggleFavouriteTarget() {
        if (!allowsAction(ActionKind::Favourite)) return false;
        auto target = previewFavouriteTarget();
        if (!target.has_value()) {
            setToast(StatusToast::Severity::Warning, "No folder available to favourite");
            return false;
        }

        std::string label = decodeFilenameToUtf8(
            target->filename(),
            fs.effectiveFilenameEncodingForUri(*target)
        );
        if (label.empty() && target->isRemote() && !target->host().empty()) {
            label = target->host();
        }
        auto res = fs.favourites().toggle(*target, label);
        if (!res) {
            setToast(StatusToast::Severity::Error, res.error().message);
            return false;
        }

        const bool nowFav = *res;
        const std::string displayName = label.empty() ? fs.displayPathForUri(*target) : label;
        if (nowFav) {
            setToast(StatusToast::Severity::Success, "Added to Favourites (Page 1): " + displayName);
        } else {
            setToast(StatusToast::Severity::Info, "Removed from Favourites: " + displayName);
        }

        if (atSourcesRoot) {
            rebuildSourcesRows(true);
        } else {
            const std::string canonical = target->toString(false);
            for (auto& r : rowList) {
                if (r.kind == BrowserRow::Kind::Entry && r.entry.isDirectory() && r.uri == canonical) {
                    r.isFavourite = nowFav;
                }
            }
        }
        return nowFav;
    }

    std::optional<Uri> BrowserController::previewPasteDestination() const {
        if (atSourcesRoot || !currentDir.isValid())
            return std::nullopt;

        const auto* row = focusedRow();
        if (!row)
            return currentDir;

        if (row->kind == BrowserRow::Kind::Entry) {
            return FileSystem::resolvePasteDestination(currentDir, row->entry);
        }
        return currentDir;
    }

    std::vector<Uri> BrowserController::gatherActionTargets() const {
        std::vector<Uri> targets;
        if (!selectedUris.empty()) {
            // Preserve deterministic row order for multi-selected items
            for (const auto& row : rowList) {
                if (row.selectable && selectedUris.find(row.uri) != selectedUris.end()) {
                    if (auto parsed = Uri::parse(row.uri); parsed.ok())
                        targets.push_back(std::move(*parsed));
                }
            }
            // Also include any selected URI from outside current filter if present
            for (const auto& uriStr : selectedUris) {
                bool alreadyAdded = false;
                for (const auto& t : targets) {
                    if (t.toString(false) == uriStr) {
                        alreadyAdded = true;
                        break;
                    }
                }
                if (!alreadyAdded) {
                    if (auto parsed = Uri::parse(uriStr); parsed.ok())
                        targets.push_back(std::move(*parsed));
                }
            }
            return targets;
        }

        if (const auto* row = focusedRow(); row && row->selectable) {
            if (auto parsed = Uri::parse(row->uri); parsed.ok())
                targets.push_back(std::move(*parsed));
        }
        return targets;
    }

    void BrowserController::executeCopyOrCut(bool isCut) {
        auto targets = gatherActionTargets();
        if (targets.empty()) {
            setToast(StatusToast::Severity::Warning, "Nothing selectable focused");
            return;
        }

        clip.mode = isCut ? ClipboardMode::Cut : ClipboardMode::Copy;
        clip.items = std::move(targets);
        selectMode = false;
        selectedUris.clear();
        pane = FocusPane::FileList;

        const std::string verb = isCut ? "Cut " : "Copied ";
        if (clip.items.size() == 1) {
            setToast(StatusToast::Severity::Success, verb + clip.items.front().filename());
        } else {
            setToast(
                StatusToast::Severity::Success,
                verb + std::to_string(clip.items.size()) + " items"
            );
        }
    }

    void BrowserController::exitSelectMode() {
        if (!selectMode && selectedUris.empty())
            return;
        selectMode = false;
        selectedUris.clear();
        contextMenuModal.reset();
        if (pane == FocusPane::ContextMenu || pane == FocusPane::ActionsRail) {
            pane = FocusPane::FileList;
        }
        setToast(StatusToast::Severity::Info, "Selection cleared");
    }

    void BrowserController::clearClipboard() {
        if (clip.empty())
            return;
        clip.clear();
        setToast(StatusToast::Severity::Info, "Clipboard cleared");
    }

} // namespace kitfs::ui
