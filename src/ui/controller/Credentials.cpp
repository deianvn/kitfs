#include "kitfs/ui/BrowserController.hpp"

#include <algorithm>

namespace kitfs::ui {

    namespace {
        const std::vector<std::string>& lowerOsk() {
            static const std::vector<std::string> rows {
                "1234567890-_",
                "qwertyuiop@.",
                "asdfghjkl:/!",
                "zxcvbnm#$%^&"
            };
            return rows;
        }

        const std::vector<std::string>& upperOsk() {
            static const std::vector<std::string> rows {
                "1234567890+=",
                "QWERTYUIOP@.",
                "ASDFGHJKL:?*",
                "ZXCVBNM~()[]"
            };
            return rows;
        }

    } // namespace

    const std::vector<std::string>& BrowserController::oskRows(bool upper) {
        return upper ? upperOsk() : lowerOsk();
    }

    void BrowserController::openCredentialsPrompt(
        const Uri& targetUri,
        const Error& err,
        PendingOperation pending
    ) {
        CredentialsDialogState dlg;
        dlg.targetUri = targetUri;
        dlg.endpointKey = targetUri.endpointKey();
        dlg.title = "Reconnect & Sign In (" + std::string(protocolBadge(targetUri.protocol())) + ")";
        dlg.message = err.message.empty() ? ("Credentials needed for " + targetUri.displayString()) : err.message;
        dlg.showDomain = (targetUri.protocol() == Protocol::Smb || targetUri.protocol() == Protocol::Smbs);
        dlg.showSaveCredentials = fs.credentials().isPersistenceEnabled();
        dlg.saveCredentials = dlg.showSaveCredentials;

        if (auto existing = fs.credentials().findForUri(targetUri); existing.has_value()) {
            dlg.username = existing->username;
            dlg.domain = existing->domain;
        } else if (!targetUri.username().empty()) {
            dlg.username = targetUri.username();
        }

        dlg.focusedField = dlg.username.empty()
            ? CredentialsDialogState::Field::Username
            : CredentialsDialogState::Field::Password;

        credsModal = std::move(dlg);
        pendingOp = std::move(pending);
        pane = FocusPane::CredentialsModal;
    }

    bool BrowserController::wantsTextInput() const noexcept {
        if (pane == FocusPane::NewFolderModal && newFolderModal && !newFolderModal->oskOpen) {
            return newFolderModal->focusedField == NewFolderDialogState::Field::Name;
        }
        if (pane != FocusPane::CredentialsModal || !credsModal || credsModal->oskOpen) return false;
        using Field = CredentialsDialogState::Field;
        const auto field = credsModal->focusedField;
        return field == Field::Username || field == Field::Password || field == Field::Domain;
    }

    std::string* BrowserController::activeCredentialTextBuffer() {
        if (!credsModal)
            return nullptr;
        switch (credsModal->focusedField) {
            case CredentialsDialogState::Field::Username: return &credsModal->username;
            case CredentialsDialogState::Field::Password: return &credsModal->password;
            case CredentialsDialogState::Field::Domain: return &credsModal->domain;
            default: return nullptr;
        }
    }

    void BrowserController::handleTextInput(char ch) {
        if (ch < 32 || ch > 126)
            return;
        if (pane == FocusPane::NewFolderModal && newFolderModal) {
            newFolderModal->folderName.push_back(ch);
            newFolderModal->errorMessage.clear();
            return;
        }
        if (pane != FocusPane::CredentialsModal || !credsModal)
            return;
        if (auto* buf = activeCredentialTextBuffer())
            buf->push_back(ch);
    }

    void BrowserController::handleTextBackspace() {
        if (pane == FocusPane::NewFolderModal && newFolderModal) {
            if (!newFolderModal->folderName.empty()) {
                newFolderModal->folderName.pop_back();
                newFolderModal->errorMessage.clear();
            }
            return;
        }
        if (pane != FocusPane::CredentialsModal || !credsModal)
            return;
        if (auto* buf = activeCredentialTextBuffer(); buf && !buf->empty())
            buf->pop_back();
    }

    void BrowserController::handleOskCommand(NavCommand cmd) {
        if (!credsModal)
            return;
        const auto& rows = oskRows(credsModal->oskUpper);
        // Extra bottom utility row: SHIFT | SPACE | BKSP | DONE
        const int totalRows = static_cast<int>(rows.size()) + 1;

        auto rowLen = [&](int r) -> int {
            if (r < static_cast<int>(rows.size()))
                return static_cast<int>(rows[static_cast<std::size_t>(r)].size());
            return 4;
        };

        switch (cmd) {
            case NavCommand::Up:
                credsModal->oskRow = (credsModal->oskRow + totalRows - 1) % totalRows;
                credsModal->oskCol = std::min(credsModal->oskCol, rowLen(credsModal->oskRow) - 1);
                break;
            case NavCommand::Down:
                credsModal->oskRow = (credsModal->oskRow + 1) % totalRows;
                credsModal->oskCol = std::min(credsModal->oskCol, rowLen(credsModal->oskRow) - 1);
                break;
            case NavCommand::Left: {
                const int len = rowLen(credsModal->oskRow);
                credsModal->oskCol = (credsModal->oskCol + len - 1) % len;
                break;
            }
            case NavCommand::Right: {
                const int len = rowLen(credsModal->oskRow);
                credsModal->oskCol = (credsModal->oskCol + 1) % len;
                break;
            }
            case NavCommand::Back:
                credsModal->oskOpen = false;
                break;
            case NavCommand::Confirm:
                if (credsModal->oskRow < static_cast<int>(rows.size())) {
                    const char ch = rows[static_cast<std::size_t>(credsModal->oskRow)]
                                        [static_cast<std::size_t>(credsModal->oskCol)];
                    handleTextInput(ch);
                } else {
                    switch (credsModal->oskCol) {
                        case 0: credsModal->oskUpper = !credsModal->oskUpper; break;
                        case 1: handleTextInput(' '); break;
                        case 2: handleTextBackspace(); break;
                        case 3: credsModal->oskOpen = false; break;
                        default: break;
                    }
                }
                break;
        }
    }

    void BrowserController::handleCredentialsCommand(NavCommand cmd) {
        if (!credsModal) {
            pane = FocusPane::FileList;
            return;
        }

        if (credsModal->oskOpen) {
            handleOskCommand(cmd);
            return;
        }

        std::vector<CredentialsDialogState::Field> order;
        order.push_back(CredentialsDialogState::Field::Username);
        order.push_back(CredentialsDialogState::Field::Password);
        order.push_back(CredentialsDialogState::Field::Connect);
        order.push_back(CredentialsDialogState::Field::Cancel);
        if (credsModal->showSaveCredentials)
            order.push_back(CredentialsDialogState::Field::SaveCredentials);
        if (credsModal->showDomain) {
            order.push_back(CredentialsDialogState::Field::Advanced);
            if (credsModal->advancedOpen)
                order.push_back(CredentialsDialogState::Field::Domain);
        }

        int curIdx = 0;
        for (int i = 0; i < static_cast<int>(order.size()); ++i) {
            if (order[static_cast<std::size_t>(i)] == credsModal->focusedField) {
                curIdx = i;
                break;
            }
        }

        switch (cmd) {
            case NavCommand::Up:
                curIdx = (curIdx + static_cast<int>(order.size()) - 1) % static_cast<int>(order.size());
                credsModal->focusedField = order[static_cast<std::size_t>(curIdx)];
                break;
            case NavCommand::Down:
                curIdx = (curIdx + 1) % static_cast<int>(order.size());
                credsModal->focusedField = order[static_cast<std::size_t>(curIdx)];
                break;
            case NavCommand::Right:
                if (credsModal->focusedField == CredentialsDialogState::Field::Advanced) {
                    credsModal->advancedOpen = true;
                } else if (credsModal->focusedField == CredentialsDialogState::Field::SaveCredentials) {
                    credsModal->saveCredentials = !credsModal->saveCredentials;
                } else {
                    curIdx = (curIdx + 1) % static_cast<int>(order.size());
                    credsModal->focusedField = order[static_cast<std::size_t>(curIdx)];
                }
                break;
            case NavCommand::Left:
                if (credsModal->focusedField == CredentialsDialogState::Field::Advanced) {
                    credsModal->advancedOpen = false;
                } else if (credsModal->focusedField == CredentialsDialogState::Field::SaveCredentials) {
                    credsModal->saveCredentials = !credsModal->saveCredentials;
                } else {
                    cancelCredentialsModal();
                }
                break;
            case NavCommand::Back:
                cancelCredentialsModal();
                break;
            case NavCommand::Confirm:
                if (credsModal->focusedField == CredentialsDialogState::Field::SaveCredentials) {
                    credsModal->saveCredentials = !credsModal->saveCredentials;
                } else if (credsModal->focusedField == CredentialsDialogState::Field::Connect) {
                    submitCredentials();
                } else if (credsModal->focusedField == CredentialsDialogState::Field::Cancel) {
                    cancelCredentialsModal();
                } else if (credsModal->focusedField == CredentialsDialogState::Field::Advanced) {
                    toggleAdvancedCredentials();
                } else {
                    credsModal->oskOpen = true;
                    credsModal->oskRow = 1;
                    credsModal->oskCol = 0;
                }
                break;
        }
    }

    void BrowserController::focusCredentialField(CredentialsDialogState::Field field, bool openOsk) {
        if (pane != FocusPane::CredentialsModal || !credsModal)
            return;
        credsModal->focusedField = field;
        credsModal->oskOpen = openOsk;
        if (openOsk) {
            credsModal->oskRow = 1;
            credsModal->oskCol = 0;
        }
    }

    void BrowserController::tapCredentialsOskKey(int row, int col) {
        if (pane != FocusPane::CredentialsModal || !credsModal || !credsModal->oskOpen)
            return;
        const auto& rows = oskRows(credsModal->oskUpper);
        if (row >= 0 && row < static_cast<int>(rows.size())) {
            const auto& rowStr = rows[static_cast<std::size_t>(row)];
            if (col >= 0 && col < static_cast<int>(rowStr.size())) {
                credsModal->oskRow = row;
                credsModal->oskCol = col;
                handleTextInput(rowStr[static_cast<std::size_t>(col)]);
            }
        } else if (row == static_cast<int>(rows.size())) {
            credsModal->oskRow = row;
            credsModal->oskCol = std::clamp(col, 0, 3);
            switch (col) {
                case 0: credsModal->oskUpper = !credsModal->oskUpper; break;
                case 1: handleTextInput(' '); break;
                case 2: handleTextBackspace(); break;
                case 3: credsModal->oskOpen = false; break;
                default: break;
            }
        }
    }

    void BrowserController::toggleSaveCredentials() {
        if (pane != FocusPane::CredentialsModal || !credsModal || !credsModal->showSaveCredentials)
            return;
        credsModal->focusedField = CredentialsDialogState::Field::SaveCredentials;
        credsModal->saveCredentials = !credsModal->saveCredentials;
    }

    void BrowserController::toggleAdvancedCredentials() {
        if (pane != FocusPane::CredentialsModal || !credsModal || !credsModal->showDomain)
            return;
        credsModal->focusedField = CredentialsDialogState::Field::Advanced;
        credsModal->oskOpen = false;
        credsModal->advancedOpen = !credsModal->advancedOpen;
    }

    void BrowserController::confirmCredentialsModal() {
        if (pane == FocusPane::CredentialsModal && credsModal) {
            submitCredentials();
        }
    }

    void BrowserController::cancelCredentialsModal() {
        if (pane != FocusPane::CredentialsModal)
            return;
        credsModal.reset();
        pendingOp = {};
        pane = FocusPane::FileList;
        setToast(StatusToast::Severity::Info, "Sign-in cancelled");
    }

    void BrowserController::submitCredentials() {
        if (!credsModal)
            return;

        Credentials creds;
        creds.username = credsModal->username;
        creds.password = credsModal->password;
        creds.domain = credsModal->domain;
        creds.anonymous = creds.username.empty() && creds.password.empty();

        const bool saveToVault = credsModal->showSaveCredentials && credsModal->saveCredentials;
        const Uri targetUri = credsModal->targetUri;
        PendingOperation op = std::move(pendingOp);
        pendingOp = {};
        credsModal.reset();
        pane = FocusPane::FileList;

        fs.credentials().setForUri(targetUri, std::move(creds), saveToVault);
        fs.disconnect(targetUri);

        // Immediately reconnect and retry the interrupted operation!
        switch (op.kind) {
            case PendingKind::CreateZip:
                beginCreateZip(std::move(op.pasteSources), std::move(op.pasteDestDir));
                break;
            case PendingKind::Browse:
                openUri(op.targetUri);
                break;
            case PendingKind::OpenFile:
                requestOpenFile(op.targetUri);
                break;
            case PendingKind::OpenWith:
            case PendingKind::Run:
            case PendingKind::Custom: {
                (void)invokeFileAction(op.kind, op.targetUri, std::move(op.customId));
                break;
            }
            case PendingKind::SelectDirectory:
                selectDirectoryUri(op.targetUri);
                break;
            case PendingKind::Paste:
                if (op.pastePolicy.has_value()) {
                    executePaste(op.pasteSources, op.pasteDestDir, op.pasteIsCut, *op.pastePolicy);
                } else {
                    beginPaste();
                }
                break;
            case PendingKind::Extract:
                beginExtract(op.targetUri, op.extractMode);
                break;
            case PendingKind::None:
                break;
        }
    }

    bool BrowserController::openNewFolderDialog() {
        if (!isActionEnabled(ActionKind::NewFolder)) return false;
        NewFolderDialogState dlg;
        dlg.parentDir = currentDir;
        dlg.focusedField = NewFolderDialogState::Field::Name;
        newFolderModal = std::move(dlg);
        contextMenuModal.reset();
        pane = FocusPane::NewFolderModal;
        return true;
    }

    void BrowserController::focusNewFolderField(NewFolderDialogState::Field field, bool openOsk) {
        if (pane != FocusPane::NewFolderModal || !newFolderModal) return;
        newFolderModal->focusedField = field;
        if (field == NewFolderDialogState::Field::Name && openOsk) {
            newFolderModal->oskOpen = true;
            newFolderModal->oskRow = 0;
            newFolderModal->oskCol = 0;
        } else {
            newFolderModal->oskOpen = false;
        }
    }

    void BrowserController::tapNewFolderOskKey(int row, int col) {
        if (pane != FocusPane::NewFolderModal || !newFolderModal) return;
        const auto& rows = oskRows(newFolderModal->oskUpper);
        const int totalRows = static_cast<int>(rows.size()) + 1;
        if (row < 0 || row >= totalRows) return;
        if (row < static_cast<int>(rows.size())) {
            const auto& rstr = rows[static_cast<std::size_t>(row)];
            if (col < 0 || col >= static_cast<int>(rstr.size())) return;
            newFolderModal->folderName.push_back(rstr[static_cast<std::size_t>(col)]);
            newFolderModal->errorMessage.clear();
        } else {
            if (col == 0) newFolderModal->oskUpper = !newFolderModal->oskUpper;
            else if (col == 1) {
                newFolderModal->folderName.push_back(' ');
                newFolderModal->errorMessage.clear();
            } else if (col == 2) {
                if (!newFolderModal->folderName.empty()) {
                    newFolderModal->folderName.pop_back();
                    newFolderModal->errorMessage.clear();
                }
            } else if (col == 3) {
                newFolderModal->oskOpen = false;
                newFolderModal->focusedField = NewFolderDialogState::Field::Create;
            }
        }
    }

    void BrowserController::cancelNewFolderModal() {
        newFolderModal.reset();
        if (pane == FocusPane::NewFolderModal) pane = FocusPane::FileList;
    }

    bool BrowserController::confirmNewFolderModal() {
        if (pane != FocusPane::NewFolderModal || !newFolderModal) return false;
        std::string name = newFolderModal->folderName;
        while (!name.empty() && (name.front() == ' ' || name.front() == '\t')) name.erase(name.begin());
        while (!name.empty() && (name.back() == ' ' || name.back() == '\t')) name.pop_back();

        if (name.empty()) {
            newFolderModal->errorMessage = "Folder name cannot be empty.";
            newFolderModal->focusedField = NewFolderDialogState::Field::Name;
            return false;
        }
        if (name == "." || name == ".." ||
            name.find('/') != std::string::npos ||
            name.find('\\') != std::string::npos) {
            newFolderModal->errorMessage = "Folder name cannot contain '/', '\\', or '..'.";
            newFolderModal->focusedField = NewFolderDialogState::Field::Name;
            return false;
        }

        const Uri parent = newFolderModal->parentDir;
        const Uri newDirUri = parent.child(name);
        const auto res = fs.mkdir(newDirUri, /*recursive=*/false);
        if (!res) {
            if (res.error().isAuthError()) {
                newFolderModal.reset();
                PendingOperation pending;
                pending.kind = PendingKind::Browse;
                pending.targetUri = parent;
                openCredentialsPrompt(parent, res.error(), std::move(pending));
                return false;
            }
            newFolderModal->errorMessage = res.error().message.empty()
                ? "Failed to create folder."
                : res.error().message;
            return false;
        }

        newFolderModal.reset();
        pane = FocusPane::FileList;
        const std::string createdUriStr = newDirUri.toString();
        refresh();
        for (int i = 0; i < static_cast<int>(rowList.size()); ++i) {
            if (rowList[static_cast<std::size_t>(i)].uri == createdUriStr) {
                rowIndex = i;
                clampScroll();
                break;
            }
        }
        setToast(StatusToast::Severity::Success, "Created folder '" + name + "'");
        return true;
    }

    void BrowserController::handleNewFolderOskCommand(NavCommand cmd) {
        if (!newFolderModal) return;
        const auto& rows = oskRows(newFolderModal->oskUpper);
        const int totalRows = static_cast<int>(rows.size()) + 1;
        auto rowLen = [&](int r) -> int {
            return r < static_cast<int>(rows.size()) ? static_cast<int>(rows[static_cast<std::size_t>(r)].size()) : 4;
        };
        switch (cmd) {
            case NavCommand::Up:
                newFolderModal->oskRow = (newFolderModal->oskRow + totalRows - 1) % totalRows;
                newFolderModal->oskCol = std::min(newFolderModal->oskCol, rowLen(newFolderModal->oskRow) - 1);
                break;
            case NavCommand::Down:
                newFolderModal->oskRow = (newFolderModal->oskRow + 1) % totalRows;
                newFolderModal->oskCol = std::min(newFolderModal->oskCol, rowLen(newFolderModal->oskRow) - 1);
                break;
            case NavCommand::Left: {
                const int len = rowLen(newFolderModal->oskRow);
                newFolderModal->oskCol = (newFolderModal->oskCol + len - 1) % len;
                break;
            }
            case NavCommand::Right: {
                const int len = rowLen(newFolderModal->oskRow);
                newFolderModal->oskCol = (newFolderModal->oskCol + 1) % len;
                break;
            }
            case NavCommand::Confirm:
                tapNewFolderOskKey(newFolderModal->oskRow, newFolderModal->oskCol);
                break;
            case NavCommand::Back:
                newFolderModal->oskOpen = false;
                break;
        }
    }

    void BrowserController::handleNewFolderCommand(NavCommand cmd) {
        if (!newFolderModal) {
            pane = FocusPane::FileList;
            return;
        }
        if (newFolderModal->oskOpen) {
            handleNewFolderOskCommand(cmd);
            return;
        }
        using F = NewFolderDialogState::Field;
        switch (cmd) {
            case NavCommand::Back:
                cancelNewFolderModal();
                break;
            case NavCommand::Up:
                if (newFolderModal->focusedField == F::Create || newFolderModal->focusedField == F::Cancel)
                    newFolderModal->focusedField = F::Name;
                else
                    newFolderModal->focusedField = F::Create;
                break;
            case NavCommand::Down:
                if (newFolderModal->focusedField == F::Name)
                    newFolderModal->focusedField = F::Create;
                else
                    newFolderModal->focusedField = F::Name;
                break;
            case NavCommand::Left:
            case NavCommand::Right:
                if (newFolderModal->focusedField == F::Create) newFolderModal->focusedField = F::Cancel;
                else if (newFolderModal->focusedField == F::Cancel) newFolderModal->focusedField = F::Create;
                break;
            case NavCommand::Confirm:
                if (newFolderModal->focusedField == F::Name) {
                    if (!newFolderModal->folderName.empty()) {
                        (void)confirmNewFolderModal();
                    } else {
                        newFolderModal->oskOpen = true;
                        newFolderModal->oskRow = 0;
                        newFolderModal->oskCol = 0;
                    }
                } else if (newFolderModal->focusedField == F::Create) {
                    (void)confirmNewFolderModal();
                } else {
                    cancelNewFolderModal();
                }
                break;
        }
    }

} // namespace kitfs::ui
